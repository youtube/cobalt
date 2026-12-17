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

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "build/build_config.h"
#include "starboard/benchmark/player/endurance_player_driver.h"
#include "starboard/benchmark/player/endurance_stress_support.h"
#include "starboard/common/log.h"
#include "starboard/common/thread_platform.h"
#include "starboard/player.h"
#include "starboard/testing/fake_graphics_context_provider.h"
#include "testing/gtest/include/gtest/gtest.h"

#if defined(__linux__) || defined(__ANDROID__)
#include <unistd.h>
#endif

#if defined(__ANDROID__)
#include "starboard/android/shared/video_window.h"
#include "third_party/jni_zero/jni_zero.h"
#endif

// Starboard features can be overridden where the Android player reads them,
// see starboard/android/shared/player_create.cc.
#if defined(__ANDROID__) && !BUILDFLAG(IS_STARBOARD)
#define ENDURANCE_CAN_OVERRIDE_STARBOARD_FEATURES 1
#include "starboard/shared/starboard/feature_list.h"  // nogncheck
#include "starboard/testing/scoped_feature_list.h"    // nogncheck
#else
#define ENDURANCE_CAN_OVERRIDE_STARBOARD_FEATURES 0
#endif

namespace starboard {
namespace {

using Clock = EndurancePlayerDriver::Clock;
using WallClock = std::chrono::system_clock;

// Options are read from --endurance_<name>=<value> flags on the test command
// line. The prefix keeps them apart from the flags of the test runner and of
// Google Benchmark.
struct EnduranceOptions {
  int iterations = 20;
  int gap_ms = 0;
  int seeks = 0;
  // Wall time to keep each player playing after it presents; 0 destroys it
  // straight away.
  int playback_ms = 0;
  int hang_timeout_ms = 30'000;
  // The feed model (EndurancePlayerDriver::FeedModel); all 0 hands samples
  // to the player as fast as it asks.
  int feed_first_write_delay_ms = 0;
  int feed_samples_per_write = 0;
  int feed_write_interval_ms = 0;
  // The `max_video_resolution` set for the players through the player
  // settings extension, for example "width=1920; height=1920"; empty sets
  // none.
  std::string max_video_resolution;
  std::string video_spec = "vertical_1080p_24_fps_399_av1.dmp";
  std::vector<std::string> video_files = {"vertical_1080p_24_fps_399_av1.dmp"};
  // An empty audio file creates video-only players.
  std::string audio_file = "beneath_the_canopy_aac_stereo.dmp";
  SbPlayerOutputMode output_mode = kSbPlayerOutputModePunchOut;
  std::string output_mode_name = "punch_out";
  EndurancePlayerDriver::ColorMetadataMode color_mode =
      EndurancePlayerDriver::ColorMetadataMode::kDefault;
  std::string color_mode_name = "default";
  // Must be absolute: the working directory of a test app is not writable.
  std::string csv_path;
  // Starboard experimental features for the created players.
  std::map<std::string, int64_t> experimental_features;
  // Stress modes (all default OFF so existing behavior is unchanged):
  // Mode 1: mid-startup / mid-seek abort.
  AbortPhase abort_phase = AbortPhase::kNone;
  std::string abort_phase_name = "none";
  int abort_delay_ms = 0;
  int abort_every = 1;
  // Mode 2: wall-clock present deadline + abandon + 0 ms retry burst.
  int present_timeout_ms = 0;
  int abandon_retries = 0;
  // Mode 3: target 0 us on every Nth iteration's first seek. On Android API <
  // 34, SbPlayerSeek tears down and recreates MediaCodec unless
  // Media.EnableFlushDuringSeek=1 is enabled.
  int seek_zero_every = 0;
  // Mode 5: in-process resident memory ballast + CPU contention threads.
  int memory_ballast_mb = 0;
  int cpu_load_threads = 0;
  int cpu_duty_pct = 75;
  // In-player ABR resolution switching during playback (default OFF).
  std::string switch_videos_spec;
  std::vector<std::string> switch_videos;
  int switch_every_ms = 0;
  // Concurrent two-decoder stress mode (default OFF; forces vendor-level
  // hardware MediaCodec overlap that the production web app does not create
  // on purpose).
  ConcurrentMode concurrent_mode = ConcurrentMode::kNone;
  std::string concurrent_mode_name = "none";
  std::string holder_video;
  int holder_recreate_every = 0;
  int overlap_ms = 0;
  // Minimum ratio (0..1) of estimated presented-to-due video frames during
  // playback before marking the iteration as playback_video_stalled (0 = off;
  // columns are still populated).
  double min_presented_ratio = 0.0;
  // Start trigger mode (default OFF): blocks before iteration 0 (or every Nth
  // iteration when trigger_every >= 1) until the Android video surface returns
  // after being lost (`surface`) or a trigger file appears (`file:<path>`).
  StartTriggerSpec start_trigger;
  int trigger_every = 0;
  int trigger_timeout_ms = 120'000;
};

std::string CollectFlags(std::map<std::string, std::string>* out_flags) {
  constexpr char kPrefix[] = "--endurance_";
  constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
  // ::testing::internal::GetArgvs() is an internal GoogleTest API, used here
  // (as in benchmark_gtest_wrapper.cc) because starboard_test_main owns main()
  // and this is the only way to see the full test command line.
  for (const std::string& arg : ::testing::internal::GetArgvs()) {
    if (arg.rfind("--endurance", 0) != 0) {
      continue;
    }
    const size_t equals = arg.rfind(kPrefix, 0) == 0 ? arg.find('=', kPrefixLen)
                                                     : std::string::npos;
    if (equals == kPrefixLen || equals == std::string::npos) {
      return "Malformed flag '" + arg +
             "' (expected --endurance_<name>=<value>)";
    }
    const std::string name = arg.substr(kPrefixLen, equals - kPrefixLen);
    if (!out_flags->emplace(name, arg.substr(equals + 1)).second) {
      return "Duplicate flag '--endurance_" + name + "'";
    }
  }
  return "";
}

// Parses a comma-separated list of .dmp clip names into |out_files|. Returns an
// error message if the list or any entry is empty or contains whitespace.
std::string ParseVideoFiles(std::string_view value,
                            std::string_view flag_name,
                            std::vector<std::string>* out_files) {
  if (value.empty()) {
    return std::string(flag_name) + " must not be empty";
  }
  out_files->clear();
  size_t start = 0;
  while (start <= value.size()) {
    size_t end = value.find(',', start);
    if (end == std::string_view::npos) {
      end = value.size();
    }
    const std::string_view entry = value.substr(start, end - start);
    if (entry.empty() || entry.find_first_of(" \t") != std::string_view::npos) {
      return std::string(flag_name) + " has invalid clip entry '" +
             std::string(entry) + "'";
    }
    out_files->emplace_back(entry);
    start = end + 1;
  }
  return "";
}

// Parses "Key1=1,Key2=0" into |out_features|. Returns an error message naming
// the offending or duplicate entry, or an empty string if valid.
std::string ParseExperimentalFeatures(
    std::string_view value,
    std::map<std::string, int64_t>* out_features) {
  if (value.empty()) {
    return "--endurance_experimental_features must not be empty";
  }
  size_t start = 0;
  while (start <= value.size()) {
    size_t end = value.find(',', start);
    if (end == std::string_view::npos) {
      end = value.size();
    }
    // Only read here; the error messages and the key need their own copy.
    const std::string entry(value.substr(start, end - start));
    const size_t equals = entry.find('=');
    if (equals == 0 || equals == std::string::npos ||
        entry.find_first_of(" \t") != std::string::npos) {
      return "--endurance_experimental_features has malformed entry '" + entry +
             "' (expected Key=<integer>)";
    }
    int64_t feature_value;
    const char* value_begin = entry.data() + equals + 1;
    const char* value_end = entry.data() + entry.size();
    auto [ptr, error] = std::from_chars(value_begin, value_end, feature_value);
    if (error != std::errc() || ptr != value_end || value_begin == value_end) {
      return "--endurance_experimental_features has malformed entry '" + entry +
             "' (expected Key=<integer>)";
    }
    const std::string key = entry.substr(0, equals);
    if (!out_features->emplace(key, feature_value).second) {
      return "--endurance_experimental_features lists duplicate key '" + key +
             "' in '" + entry + "'";
    }
    start = end + 1;
  }
  return "";
}

std::string FormatExperimentalFeatures(
    const std::map<std::string, int64_t>& features) {
  if (features.empty()) {
    return "none";
  }
  std::string result;
  for (const auto& [key, value] : features) {
    result += (result.empty() ? "" : ",") + key + "=" + std::to_string(value);
  }
  return result;
}

bool ParseInt(std::string_view value, int min_value, int* out_value) {
  const char* end = value.data() + value.size();
  auto [ptr, error] = std::from_chars(value.data(), end, *out_value);
  return error == std::errc() && ptr == end && *out_value >= min_value;
}

// An integer flag --endurance_<name>, read into |out| when it is given.
struct IntFlag {
  const char* name;
  int min_value;
  int max_value;
  int* out;
};

// The |max_value| of an IntFlag that has no upper limit.
constexpr int kNoMaximum = std::numeric_limits<int>::max();

// Says which values |flag| takes, to follow "--endurance_<name> must be ".
std::string DescribeRange(const IntFlag& flag) {
  if (flag.max_value == kNoMaximum && flag.min_value == 1) {
    return "a positive integer";
  }
  if (flag.max_value == kNoMaximum && flag.min_value == 0) {
    return "a non-negative integer";
  }
  return "an integer from " + std::to_string(flag.min_value) + " to " +
         std::to_string(flag.max_value);
}

// One of the values a flag can name.
template <typename T>
struct NamedChoice {
  const char* name;
  T value;
};

// Sets |out| to the choice that |value| names. Returns an error message that
// lists the choices if it names none, or an empty string.
template <typename T, size_t N>
std::string ParseChoice(std::string_view flag_name,
                        std::string_view value,
                        const NamedChoice<T> (&choices)[N],
                        T* out) {
  for (const NamedChoice<T>& choice : choices) {
    if (value == choice.name) {
      *out = choice.value;
      return "";
    }
  }
  std::string names;
  for (size_t i = 0; i < N; ++i) {
    if (i > 0) {
      names += N == 2 ? " or " : (i + 1 == N ? ", or " : ", ");
    }
    names += choices[i].name;
  }
  std::string error = "--endurance_";
  error += flag_name;
  error += " must be ";
  error += names;
  return error;
}

// Returns an error message, or an empty string if all flags are valid.
std::string ParseOptions(EnduranceOptions* options) {
  std::map<std::string, std::string> flags;
  const std::string flags_error = CollectFlags(&flags);
  if (!flags_error.empty()) {
    return flags_error;
  }
  auto take_flag = [&flags](const char* name) -> std::optional<std::string> {
    auto it = flags.find(name);
    if (it == flags.end()) {
      return std::nullopt;
    }
    std::string value = std::move(it->second);
    flags.erase(it);
    return value;
  };

  // For these two it matters below whether they were given at all.
  const bool trigger_every_specified = flags.count("trigger_every") > 0;
  const bool trigger_timeout_specified = flags.count("trigger_timeout_ms") > 0;

  const IntFlag int_flags[] = {
      {"iterations", 1, kNoMaximum, &options->iterations},
      {"gap_ms", 0, kNoMaximum, &options->gap_ms},
      {"seeks", 0, kNoMaximum, &options->seeks},
      {"playback_ms", 0, kNoMaximum, &options->playback_ms},
      {"hang_timeout_ms", 1, kNoMaximum, &options->hang_timeout_ms},
      // The delay and the interval stay well below the 5 s after which a
      // player that got no data is taken to have stalled.
      {"feed_first_write_delay_ms", 0, 2'000,
       &options->feed_first_write_delay_ms},
      {"feed_samples_per_write", 0, kNoMaximum,
       &options->feed_samples_per_write},
      {"feed_write_interval_ms", 0, 1'000, &options->feed_write_interval_ms},
      {"abort_delay_ms", 0, 5'000, &options->abort_delay_ms},
      {"abort_every", 1, kNoMaximum, &options->abort_every},
      {"present_timeout_ms", 0, 30'000, &options->present_timeout_ms},
      {"abandon_retries", 0, 5, &options->abandon_retries},
      {"seek_zero_every", 0, kNoMaximum, &options->seek_zero_every},
      {"memory_ballast_mb", 0, 2'048, &options->memory_ballast_mb},
      {"cpu_load_threads", 0, 8, &options->cpu_load_threads},
      {"cpu_duty_pct", 1, 100, &options->cpu_duty_pct},
      {"switch_every_ms", 0, kNoMaximum, &options->switch_every_ms},
      {"holder_recreate_every", 0, kNoMaximum, &options->holder_recreate_every},
      {"overlap_ms", -5'000, 30'000, &options->overlap_ms},
      {"trigger_every", 0, kNoMaximum, &options->trigger_every},
      {"trigger_timeout_ms", 1, 3'600'000, &options->trigger_timeout_ms},
  };
  for (const IntFlag& flag : int_flags) {
    const std::optional<std::string> value = take_flag(flag.name);
    if (!value) {
      continue;
    }
    if (!ParseInt(*value, flag.min_value, flag.out) ||
        *flag.out > flag.max_value) {
      return std::string("--endurance_") + flag.name + " must be " +
             DescribeRange(flag);
    }
  }

  if (auto value = take_flag("max_video_resolution")) {
    // Given as <width>x<height>, which needs no quoting on a command line.
    const size_t separator = value->find('x');
    int width = 0;
    int height = 0;
    if (separator == std::string::npos ||
        !ParseInt(value->substr(0, separator), 1, &width) ||
        !ParseInt(value->substr(separator + 1), 1, &height)) {
      return "--endurance_max_video_resolution must be <width>x<height>, "
             "for example 1920x1920";
    }
    options->max_video_resolution =
        "width=" + std::to_string(width) + "; height=" + std::to_string(height);
  }
  if (auto value = take_flag("video")) {
    options->video_spec = *value;
    const std::string video_error =
        ParseVideoFiles(*value, "--endurance_video", &options->video_files);
    if (!video_error.empty()) {
      return video_error;
    }
  }
  if (auto value = take_flag("audio")) {
    options->audio_file = *value;
  }
  if (auto value = take_flag("output_mode")) {
    static constexpr NamedChoice<SbPlayerOutputMode> kChoices[] = {
        {"punch_out", kSbPlayerOutputModePunchOut},
        {"decode_to_texture", kSbPlayerOutputModeDecodeToTexture},
    };
    const std::string error =
        ParseChoice("output_mode", *value, kChoices, &options->output_mode);
    if (!error.empty()) {
      return error;
    }
    options->output_mode_name = *value;
  }
  if (auto value = take_flag("color_mode")) {
    using ColorMode = EndurancePlayerDriver::ColorMetadataMode;
    static constexpr NamedChoice<ColorMode> kChoices[] = {
        {"default", ColorMode::kDefault},
        {"hdr10", ColorMode::kHdr10},
        {"bt601", ColorMode::kBt601},
        {"abr_bt709_bt601", ColorMode::kAbrBt709Bt601},
    };
    const std::string error =
        ParseChoice("color_mode", *value, kChoices, &options->color_mode);
    if (!error.empty()) {
      return error;
    }
    options->color_mode_name = *value;
  }
  if (auto value = take_flag("experimental_features")) {
    const std::string features_error =
        ParseExperimentalFeatures(*value, &options->experimental_features);
    if (!features_error.empty()) {
      return features_error;
    }
  }
  if (auto value = take_flag("abort_phase")) {
    static constexpr NamedChoice<AbortPhase> kChoices[] = {
        {"none", AbortPhase::kNone},
        {"creating", AbortPhase::kCreating},
        {"initialized", AbortPhase::kInitialized},
        {"preroll", AbortPhase::kPreroll},
        {"seeking", AbortPhase::kSeeking},
        {"cycle", AbortPhase::kCycle},
    };
    const std::string error =
        ParseChoice("abort_phase", *value, kChoices, &options->abort_phase);
    if (!error.empty()) {
      return error;
    }
    options->abort_phase_name = *value;
  }
  if (auto value = take_flag("switch_videos")) {
    options->switch_videos_spec = *value;
    const std::string switch_error = ParseVideoFiles(
        *value, "--endurance_switch_videos", &options->switch_videos);
    if (!switch_error.empty()) {
      return switch_error;
    }
  }
  if (!options->switch_videos.empty() && options->switch_every_ms <= 0) {
    return "--endurance_switch_every_ms must be a positive integer when "
           "--endurance_switch_videos is set";
  }
  if (options->switch_every_ms > 0 && options->switch_videos.empty()) {
    return "--endurance_switch_videos must be set when "
           "--endurance_switch_every_ms is positive";
  }
  if (auto value = take_flag("concurrent_mode")) {
    static constexpr NamedChoice<ConcurrentMode> kChoices[] = {
        {"none", ConcurrentMode::kNone},
        {"holder", ConcurrentMode::kHolder},
        {"overlap", ConcurrentMode::kOverlap},
    };
    const std::string error = ParseChoice("concurrent_mode", *value, kChoices,
                                          &options->concurrent_mode);
    if (!error.empty()) {
      return error;
    }
    options->concurrent_mode_name = *value;
  }
  if (auto value = take_flag("holder_video")) {
    if (value->empty() || value->find_first_of(", \t") != std::string::npos) {
      return "--endurance_holder_video must be a single .dmp filename without "
             "commas or whitespace";
    }
    options->holder_video = *value;
  }
  if (!options->holder_video.empty() &&
      options->concurrent_mode != ConcurrentMode::kHolder) {
    return "--endurance_holder_video requires "
           "--endurance_concurrent_mode=holder";
  }
  if (options->holder_recreate_every > 0 &&
      options->concurrent_mode != ConcurrentMode::kHolder) {
    return "--endurance_holder_recreate_every requires "
           "--endurance_concurrent_mode=holder";
  }
  if (options->overlap_ms != 0 &&
      options->concurrent_mode != ConcurrentMode::kOverlap) {
    return "--endurance_overlap_ms requires "
           "--endurance_concurrent_mode=overlap";
  }
  if (options->concurrent_mode == ConcurrentMode::kOverlap &&
      options->color_mode == EndurancePlayerDriver::ColorMetadataMode::kHdr10) {
    return "--endurance_color_mode=hdr10 is not supported with "
           "--endurance_concurrent_mode=overlap because Android "
           "decode_to_texture does not support HDR";
  }
  if (auto value = take_flag("min_presented_ratio")) {
    if (!ParseBoundedDouble(*value, 0.0, 1.0, &options->min_presented_ratio)) {
      return "--endurance_min_presented_ratio must be a finite number from 0 "
             "to 1";
    }
  }
  if (auto value = take_flag("start_trigger")) {
    std::string trigger_error;
    if (!ParseStartTrigger(*value, &options->start_trigger, &trigger_error)) {
      return trigger_error;
    }
  }
  if (options->start_trigger.mode == StartTriggerMode::kNone) {
    if (trigger_every_specified && options->trigger_every > 0) {
      return "--endurance_trigger_every requires --endurance_start_trigger";
    }
    if (trigger_timeout_specified) {
      return "--endurance_trigger_timeout_ms requires "
             "--endurance_start_trigger";
    }
  }
#if !defined(__ANDROID__)
  if (options->start_trigger.mode == StartTriggerMode::kSurface) {
    return "--endurance_start_trigger=surface is only supported on Android";
  }
#endif
  options->csv_path = take_flag("csv").value_or("");
  if (!flags.empty()) {
    return "Unknown flag '--endurance_" + flags.begin()->first + "'";
  }
  if (options->csv_path.empty() || options->csv_path[0] != '/') {
    return "--endurance_csv=<absolute path> is required";
  }
  return "";
}

std::string FormatLocalTime(WallClock::time_point time) {
  const std::time_t seconds = WallClock::to_time_t(time);
  const int milliseconds =
      static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                           time.time_since_epoch())
                           .count() %
                       1000);
  std::tm local_time = {};
  localtime_r(&seconds, &local_time);
  char date_time[32];
  std::strftime(date_time, sizeof(date_time), "%Y-%m-%d %H:%M:%S", &local_time);
  char result[40];
  std::snprintf(result, sizeof(result), "%s.%03d", date_time, milliseconds);
  return result;
}

std::string FormatMilliseconds(std::optional<Clock::duration> duration) {
  if (!duration) {
    return "";
  }
  char result[32];
  std::snprintf(result, sizeof(result), "%.3f",
                std::chrono::duration<double, std::milli>(*duration).count());
  return result;
}

std::string FormatRate(std::optional<double> rate) {
  if (!rate) {
    return "";
  }
  char result[32];
  std::snprintf(result, sizeof(result), "%.6f", *rate);
  return result;
}

std::string FormatCompactDouble(double value) {
  char result[32];
  std::snprintf(result, sizeof(result), "%.6g", value);
  return result;
}

template <typename T>
std::string FormatInteger(std::optional<T> value) {
  return value ? std::to_string(*value) : "";
}

// Returns the CPU time (user and system) that all threads of this process
// have consumed so far, or nullopt if the platform cannot tell.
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
// without that file (it exists on Linux and Android).
MemoryUsage GetMemoryUsage() {
  MemoryUsage usage;
  std::unique_ptr<FILE, decltype(&std::fclose)> file(
      std::fopen("/proc/self/status", "r"), &std::fclose);
  if (!file) {
    return usage;
  }
  char line[256];
  while (std::fgets(line, sizeof(line), file.get())) {
    long long value_kb;
    if (std::sscanf(line, "VmRSS: %lld kB", &value_kb) == 1) {
      usage.rss_kb = value_kb;
    } else if (std::sscanf(line, "VmHWM: %lld kB", &value_kb) == 1) {
      usage.rss_peak_kb = value_kb;
    }
  }
  return usage;
}

// Runs |thread_count| low-priority integer worker threads at |duty_pct| duty
// cycle for the duration of the test (Stress Mode 5).
class CpuLoadWorkers {
 public:
  CpuLoadWorkers(int thread_count, int duty_pct) : duty_pct_(duty_pct) {
    if (thread_count <= 0) {
      return;
    }
    threads_.reserve(thread_count);
    for (int idx = 0; idx < thread_count; ++idx) {
      threads_.emplace_back([this, idx] { RunWorker(idx); });
    }
    SB_LOG(INFO) << "Started " << thread_count << " CPU load thread(s) at "
                 << duty_pct_ << "% duty cycle";
  }

  CpuLoadWorkers(const CpuLoadWorkers&) = delete;
  CpuLoadWorkers& operator=(const CpuLoadWorkers&) = delete;

  ~CpuLoadWorkers() {
    if (threads_.empty()) {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped_.store(true, std::memory_order_relaxed);
    }
    condition_variable_.notify_all();
    for (std::thread& worker : threads_) {
      worker.join();
    }
  }

 private:
  void RunWorker(int worker_index) {
    SetCurrentThreadName("cpu_load");
#if defined(__linux__) || defined(__ANDROID__)
    int nice_rc = nice(5);
    (void)nice_rc;
#endif
    // Each slice is busy for |duty_pct_| percent of its length.
    constexpr int64_t kSliceUs = 20'000;
    // Steps of busy work between two looks at the clock.
    constexpr int kStepsPerClockCheck = 1024;
    const auto busy_duration =
        std::chrono::microseconds((kSliceUs * duty_pct_) / 100);
    const auto idle_duration =
        std::chrono::microseconds(kSliceUs) - busy_duration;
    // The value is never used: the steps are there to keep a core busy.
    uint64_t state =
        kGoldenRatio64 ^ (static_cast<uint64_t>(worker_index) + 1ULL);
    volatile uint64_t local_sink = 0;

    while (!stopped_.load(std::memory_order_relaxed)) {
      const Clock::time_point busy_until = Clock::now() + busy_duration;
      while (!stopped_.load(std::memory_order_relaxed) &&
             Clock::now() < busy_until) {
        for (int step = 0; step < kStepsPerClockCheck; ++step) {
          state = XorShift64(state);
        }
        local_sink = state;
      }
      if (idle_duration > std::chrono::microseconds::zero() &&
          !stopped_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_variable_.wait_for(lock, idle_duration, [this] {
          return stopped_.load(std::memory_order_relaxed);
        });
      }
    }
    (void)local_sink;
  }

  const int duty_pct_;
  std::mutex mutex_;
  std::condition_variable condition_variable_;
  std::atomic<bool> stopped_{false};
  std::vector<std::thread> threads_;
};

const char* OutputModeName(SbPlayerOutputMode mode) {
  return mode == kSbPlayerOutputModeDecodeToTexture ? "decode_to_texture"
                                                    : "punch_out";
}

// Ensures any raw std::thread that invokes Android Starboard SbPlayer APIs
// (which attach the native thread to the ART JVM via jni_zero) detaches cleanly
// before exiting, avoiding ART SIGABRT on native thread exit.
struct ScopedThreadTerminator {
  ~ScopedThreadTerminator() { TerminateOnThread(); }
};

// Keeps a second hardware video decoder alive in
// kSbPlayerOutputModeDecodeToTexture (video-only, SDR) on a dedicated thread
// while the main punch-out player runs its endurance loop
// (ConcurrentMode::kHolder).
class BackgroundHolderPlayer {
 public:
  struct Config {
    FakeGraphicsContextProvider* graphics_provider = nullptr;
    std::string video_file;
    std::map<std::string, int64_t> experimental_features;
    std::string max_video_resolution;
  };

  struct Failure {
    std::optional<int> error_code;
    std::string message;
  };

  struct AliveWindow {
    bool ever_alive = false;
    Clock::time_point start;
    std::optional<Clock::time_point> end;
  };

  explicit BackgroundHolderPlayer(Config config) : config_(std::move(config)) {}

  BackgroundHolderPlayer(const BackgroundHolderPlayer&) = delete;
  BackgroundHolderPlayer& operator=(const BackgroundHolderPlayer&) = delete;

  ~BackgroundHolderPlayer() { Stop(-1); }

  bool Start(int iteration) {
    if (thread_.joinable()) {
      thread_.join();
    }
    int generation = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_requested_ = false;
      ready_ = false;
      alive_ = false;
      ever_alive_ = false;
      alive_start_ = Clock::time_point();
      alive_end_.reset();
      generation = ++generation_;
    }
    thread_ = std::thread(
        [this, generation, iteration] { Run(generation, iteration); });
    std::unique_lock<std::mutex> lock(mutex_);
    ready_cv_.wait(lock, [this] { return ready_; });
    return alive_;
  }

  std::optional<Failure> Stop(int iteration) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_requested_ = true;
      if (active_helper_) {
        active_helper_->RequestStopPlayback();
      }
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    (void)iteration;
    return TakeFailure();
  }

  bool IsAlive() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return alive_;
  }

  AliveWindow GetAliveWindow() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {ever_alive_, alive_start_, alive_end_};
  }

  std::optional<Failure> TakeFailure() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::optional<Failure> out = std::move(pending_failure_);
    pending_failure_.reset();
    return out;
  }

  int generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return generation_;
  }

 private:
  void RecordFailureLocked(std::optional<int> error_code,
                           const std::string& message) {
    if (!pending_failure_.has_value()) {
      pending_failure_ = Failure{error_code, message};
    }
  }

  void Run(int generation, int start_iteration) {
    // Declared first so TerminateOnThread() runs last on every exit path,
    // after helper.~EndurancePlayerDriver() finishes any JNI calls.
    ScopedThreadTerminator thread_terminator;
    SetCurrentThreadName("endurance_hold");
    // Construct EndurancePlayerDriver on this thread so thread-local
    // Starboard experimental features and ThreadChecker bind here.
    EndurancePlayerDriver helper(config_.graphics_provider);
    helper.SetColorMetadataMode(
        EndurancePlayerDriver::ColorMetadataMode::kDefault);
    if (!config_.max_video_resolution.empty()) {
      helper.SetMaxVideoResolution(config_.max_video_resolution);
    }
    if (!config_.experimental_features.empty()) {
      helper.SetExperimentalFeatures(config_.experimental_features);
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      active_helper_ = &helper;
    }

    const EndurancePlayerDriver::PhaseResult create_result =
        helper.CreatePlayerOnly(/*audio_file=*/{}, config_.video_file,
                                kSbPlayerOutputModeDecodeToTexture);
    const EndurancePlayerDriver::InitializeTimes times =
        helper.initialize_times();
    std::optional<Clock::duration> create_dur;
    if (times.created) {
      create_dur = *times.created - times.create_start;
    }
    if (create_result == EndurancePlayerDriver::PhaseResult::kOk) {
      SB_LOG(INFO) << "Endurance concurrent holder created (id=holder, "
                   << "generation=" << generation
                   << ", iter=" << start_iteration
                   << ", output_mode=decode_to_texture, video="
                   << config_.video_file
                   << ", create_ms=" << FormatMilliseconds(create_dur) << ")";
    }

    bool started_ok = false;
    std::string startup_failure_reason;
    if (create_result == EndurancePlayerDriver::PhaseResult::kOk) {
      const EndurancePlayerDriver::PhaseResult init_result =
          helper.WaitInitializedAndStartZeroSeek();
      if (init_result == EndurancePlayerDriver::PhaseResult::kOk) {
        if (helper.FeedUntilPresenting()) {
          const Clock::time_point presenting_time = helper.GetPresentingTime();
          started_ok = true;
          SB_LOG(INFO) << "Endurance concurrent holder presenting (id=holder, "
                       << "generation=" << generation
                       << ", iter=" << start_iteration
                       << ", video=" << config_.video_file
                       << ", create_to_presenting_ms="
                       << FormatMilliseconds(presenting_time -
                                             times.create_start)
                       << ")";
        } else {
          startup_failure_reason = "presenting failed";
        }
      } else {
        startup_failure_reason = "initialize failed";
      }
    } else if (create_result ==
               EndurancePlayerDriver::PhaseResult::kOutputModeNotSupported) {
      startup_failure_reason = "decode_to_texture output mode not supported";
    } else {
      startup_failure_reason = "create failed";
    }

    if (!started_ok) {
      // Tear down any partially created holder player BEFORE waking Start() so
      // teardown never races the main iteration's CreatePlayerOnly() and the
      // error is recorded exactly once.
      if (SbPlayerIsValid(helper.GetPlayer())) {
        const Clock::time_point destroy_start = Clock::now();
        helper.DestroyPlayer();
        const Clock::time_point destroy_end = Clock::now();
        SB_LOG(INFO) << "Endurance concurrent holder destroyed (id=holder, "
                     << "generation=" << generation
                     << ", video=" << config_.video_file << ", destroy_ms="
                     << FormatMilliseconds(destroy_end - destroy_start) << ")";
      }
      const auto err = helper.GetPlayerError();
      SB_LOG(ERROR) << "Endurance concurrent holder startup failed (id=holder, "
                    << "generation=" << generation
                    << ", iter=" << start_iteration
                    << "): " << (err ? err->message : startup_failure_reason);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (err) {
          RecordFailureLocked(static_cast<int>(err->error), err->message);
        } else {
          RecordFailureLocked(std::nullopt, startup_failure_reason);
        }
        alive_ = false;
        active_helper_ = nullptr;
        ready_ = true;
      }
      ready_cv_.notify_all();
      return;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      alive_ = true;
      ever_alive_ = true;
      alive_start_ = times.create_start;
      ready_ = true;
    }
    ready_cv_.notify_all();

    bool failure_recorded = false;
    while (true) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_requested_) {
          break;
        }
      }
      const EndurancePlayerDriver::PlaybackResult playback =
          helper.Play(std::chrono::hours(1));
      if (auto err = helper.GetPlayerError()) {
        SB_LOG(ERROR) << "Endurance concurrent holder error (id=holder, "
                      << "generation=" << generation << ", code=" << err->error
                      << "): " << err->message;
        std::lock_guard<std::mutex> lock(mutex_);
        RecordFailureLocked(static_cast<int>(err->error), err->message);
        alive_ = false;
        if (!alive_end_) {
          alive_end_ = Clock::now();
        }
        failure_recorded = true;
        break;
      }
      if (playback.status == EndurancePlayerDriver::PlaybackStatus::kError) {
        SB_LOG(ERROR) << "Endurance concurrent holder playback error "
                      << "(id=holder, generation=" << generation << ")";
        std::lock_guard<std::mutex> lock(mutex_);
        RecordFailureLocked(std::nullopt, "playback error");
        alive_ = false;
        if (!alive_end_) {
          alive_end_ = Clock::now();
        }
        failure_recorded = true;
        break;
      }
      if (playback.status == EndurancePlayerDriver::PlaybackStatus::kStalled) {
        SB_LOG(ERROR) << "Endurance concurrent holder playback stalled "
                      << "(id=holder, generation=" << generation << ")";
        std::lock_guard<std::mutex> lock(mutex_);
        RecordFailureLocked(std::nullopt, "playback stalled");
        alive_ = false;
        if (!alive_end_) {
          alive_end_ = Clock::now();
        }
        failure_recorded = true;
        break;
      }
    }

    if (SbPlayerIsValid(helper.GetPlayer())) {
      const Clock::time_point destroy_start = Clock::now();
      helper.DestroyPlayer();
      const Clock::time_point destroy_end = Clock::now();
      SB_LOG(INFO) << "Endurance concurrent holder destroyed (id=holder, "
                   << "generation=" << generation
                   << ", video=" << config_.video_file << ", destroy_ms="
                   << FormatMilliseconds(destroy_end - destroy_start) << ")";
      // Only record a teardown error if Play() did not already record the
      // helper's first player error (DestroyPlayer does not clear
      // player_error_), preventing duplicate leakage into the next iteration.
      if (auto err = helper.GetPlayerError(); err && !failure_recorded) {
        std::lock_guard<std::mutex> lock(mutex_);
        RecordFailureLocked(static_cast<int>(err->error), err->message);
      }
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      alive_ = false;
      if (ever_alive_ && !alive_end_) {
        alive_end_ = Clock::now();
      }
      active_helper_ = nullptr;
    }
  }

  const Config config_;
  mutable std::mutex mutex_;
  std::condition_variable ready_cv_;
  EndurancePlayerDriver* active_helper_ = nullptr;
  bool stop_requested_ = false;
  bool ready_ = false;
  bool alive_ = false;
  bool ever_alive_ = false;
  Clock::time_point alive_start_;
  std::optional<Clock::time_point> alive_end_;
  std::optional<Failure> pending_failure_;
  int generation_ = 0;
  std::thread thread_;
};

// Manages background teardown of player N concurrently with creating player
// N+1 when ConcurrentMode::kOverlap is configured with overlap_ms < 0.
struct ActiveOverlapTeardown {
  std::thread thread;
  std::mutex start_mutex;
  std::condition_variable start_cv;
  bool started = false;
  bool active = false;
  int prev_iteration = -1;
  SbPlayerOutputMode prev_output_mode = kSbPlayerOutputModeInvalid;
  Clock::time_point destroy_start;
  Clock::time_point destroy_end;
  EndurancePlayerDriver* prev_helper = nullptr;

  void JoinIfNeeded() {
    if (thread.joinable()) {
      thread.join();
    }
  }

  ~ActiveOverlapTeardown() { JoinIfNeeded(); }
};

std::string QuoteCsvField(std::string_view field) {
  std::string result = "\"";
  for (char c : field) {
    if (c == '"') {
      result += '"';
    }
    result += (c == '\n' || c == '\r') ? ' ' : c;
  }
  return result + "\"";
}

struct IterationResult {
  int iteration = 0;
  WallClock::time_point start_time;
  std::string video;
  std::optional<Clock::duration> gap;
  std::optional<Clock::duration> create;
  std::optional<Clock::duration> create_to_initialized;
  std::optional<Clock::duration> create_to_presenting;
  int seeks_completed = 0;
  std::optional<Clock::duration> seek_median;
  std::optional<Clock::duration> seek_max;
  std::optional<Clock::duration> destroy;
  std::string status = kStatusOk;
  bool has_error = false;
  std::optional<int> error_code;
  std::string error_message;
  // Wall and process CPU time from just before the player is created until
  // the test thread has seen it presenting.
  std::optional<Clock::duration> startup_wall;
  std::optional<Clock::duration> startup_cpu;
  // Wall and process CPU time across the --endurance_seeks loop (0.0 when
  // seeks == 0 or seeks were not reached).
  std::optional<Clock::duration> seek_wall = Clock::duration::zero();
  std::optional<Clock::duration> seek_cpu = Clock::duration::zero();
  // Only set if the playback phase started (--endurance_playback_ms > 0).
  std::optional<Clock::duration> playback_wall;
  std::optional<Clock::duration> playback_cpu;
  std::optional<Clock::duration> playback_media;
  std::optional<int> playback_loops;
  std::optional<int> playback_total_video_frames;
  std::optional<int> playback_dropped_video_frames;
  std::optional<int> playback_written_video_frames;
  std::optional<Clock::duration> playback_steady_media;
  std::optional<Clock::duration> playback_steady_wall;
  std::optional<int> playback_steady_spans;
  std::optional<int> playback_early_dropped_video_frames;
  std::optional<double> playback_steady_rate;
  std::optional<Clock::duration> playback_steady_max_residual;
  std::optional<int> playback_video_switches;
  // Concurrent two-decoder columns appended at the end (empty when off).
  std::string concurrent_mode;
  std::optional<int> concurrent_alive;
  std::optional<Clock::duration> concurrent_overlap;
  // In overlap mode, teardown duration of player i-1 destroyed during this
  // iteration; keeps destroy_ms strictly for this iteration's own player.
  std::optional<Clock::duration> prev_overlap_destroy;
  // Playback video decode/presentation progress columns (appended at end; empty
  // if the playback phase did not start or there is no video stream).
  std::optional<int> playback_video_frames_due;
  std::optional<int> playback_video_frames_presented;
  std::optional<int> playback_video_first_frame_only;
  std::optional<int> playback_video_samples_written;
  std::optional<int> playback_video_samples_consumed;
  std::optional<int> playback_video_samples_consumed_preroll;
  // Start-trigger timing columns (appended at end; empty when no start trigger
  // armed on this iteration or the step was not reached).
  std::optional<Clock::duration> trigger_wait;
  std::optional<Clock::duration> trigger_to_create;
  std::optional<Clock::duration> trigger_to_initialized;
  std::optional<Clock::duration> trigger_to_presenting;
  // Read after the player is destroyed.
  MemoryUsage memory;
  std::optional<int64_t> mem_available_kb;
  // Stress mode action executed on this iteration (empty when none).
  std::string stress_action;
  // When the iteration ended; not set in rows written by the watchdog.
  std::optional<WallClock::time_point> end_time;
};

std::chrono::microseconds ChooseSeekTarget(
    std::chrono::microseconds clip_duration,
    int seek_index) {
  // Leave a 500 ms tail so post-seek preroll does not immediately hit EOS, and
  // step through 8 spread-out positions with a coprime stride (starting away
  // from 0) so consecutive seeks jump forward and backward across the clip.
  constexpr std::chrono::microseconds kTailMargin =
      std::chrono::milliseconds(500);
  constexpr int kSlots = 8;
  const std::chrono::microseconds max_seek =
      clip_duration > kTailMargin
          ? clip_duration - kTailMargin
          : std::max(std::chrono::microseconds::zero(), clip_duration / 2);
  const int slot = (seek_index * 3 + 2) % kSlots;
  return (max_seek * slot) / (kSlots - 1);
}

void UpdateSeekStats(std::vector<Clock::duration> durations,
                     IterationResult* result) {
  result->seeks_completed = static_cast<int>(durations.size());
  if (durations.empty()) {
    return;
  }
  std::sort(durations.begin(), durations.end());
  const size_t mid = durations.size() / 2;
  result->seek_median = (durations.size() % 2 == 1)
                            ? durations[mid]
                            : (durations[mid - 1] + durations[mid]) / 2;
  result->seek_max = durations.back();
}

// Writes CSV rows from the test thread and the watchdog thread, flushing every
// row so that the rows written so far survive a crash or a killed run.
class CsvWriter {
 public:
  explicit CsvWriter(FILE* file) : file_(file, &std::fclose) {}

  void WriteLine(std::string_view line) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool written =
        std::fwrite(line.data(), 1, line.size(), file_.get()) == line.size() &&
        std::fputc('\n', file_.get()) != EOF && std::fflush(file_.get()) == 0;
    if (!written && !write_failed_) {
      write_failed_ = true;
      SB_LOG(ERROR) << "Cannot write the results: " << std::strerror(errno);
    }
  }

  // True if any line could not be written in full, for example because the
  // storage is full; the file then lacks rows.
  bool write_failed() {
    std::lock_guard<std::mutex> lock(mutex_);
    return write_failed_;
  }

  void WriteRow(const IterationResult& result) {
    const long long start_epoch_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            result.start_time.time_since_epoch())
            .count();
    std::optional<long long> end_epoch_ms;
    if (result.end_time) {
      end_epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         result.end_time->time_since_epoch())
                         .count();
    }
    WriteLine(std::to_string(result.iteration) + "," +
              FormatLocalTime(result.start_time) + "," +
              std::to_string(start_epoch_ms) + "," + result.video + "," +
              FormatMilliseconds(result.gap) + "," +
              FormatMilliseconds(result.create) + "," +
              FormatMilliseconds(result.create_to_initialized) + "," +
              FormatMilliseconds(result.create_to_presenting) + "," +
              std::to_string(result.seeks_completed) + "," +
              FormatMilliseconds(result.seek_median) + "," +
              FormatMilliseconds(result.seek_max) + "," +
              FormatMilliseconds(result.destroy) + "," + result.status + "," +
              FormatInteger(result.error_code) + "," +
              (result.has_error ? QuoteCsvField(result.error_message) : "") +
              "," + FormatMilliseconds(result.startup_wall) + "," +
              FormatMilliseconds(result.startup_cpu) + "," +
              FormatMilliseconds(result.playback_wall) + "," +
              FormatMilliseconds(result.playback_cpu) + "," +
              FormatMilliseconds(result.playback_media) + "," +
              FormatInteger(result.playback_loops) + "," +
              FormatInteger(result.playback_total_video_frames) + "," +
              FormatInteger(result.playback_dropped_video_frames) + "," +
              FormatInteger(result.memory.rss_kb) + "," +
              FormatInteger(result.memory.rss_peak_kb) + "," +
              FormatInteger(end_epoch_ms) + "," +
              FormatInteger(result.playback_written_video_frames) + "," +
              FormatMilliseconds(result.playback_steady_media) + "," +
              FormatMilliseconds(result.playback_steady_wall) + "," +
              FormatInteger(result.playback_steady_spans) + "," +
              FormatInteger(result.playback_early_dropped_video_frames) + "," +
              FormatRate(result.playback_steady_rate) + "," +
              FormatMilliseconds(result.playback_steady_max_residual) + "," +
              FormatMilliseconds(result.seek_wall) + "," +
              FormatMilliseconds(result.seek_cpu) + "," + result.stress_action +
              "," + FormatInteger(result.mem_available_kb) + "," +
              FormatInteger(result.playback_video_switches) + "," +
              result.concurrent_mode + "," +
              FormatInteger(result.concurrent_alive) + "," +
              FormatMilliseconds(result.concurrent_overlap) + "," +
              FormatMilliseconds(result.prev_overlap_destroy) + "," +
              FormatInteger(result.playback_video_frames_due) + "," +
              FormatInteger(result.playback_video_frames_presented) + "," +
              FormatInteger(result.playback_video_first_frame_only) + "," +
              FormatInteger(result.playback_video_samples_written) + "," +
              FormatInteger(result.playback_video_samples_consumed) + "," +
              FormatInteger(result.playback_video_samples_consumed_preroll) +
              "," + FormatMilliseconds(result.trigger_wait) + "," +
              FormatMilliseconds(result.trigger_to_create) + "," +
              FormatMilliseconds(result.trigger_to_initialized) + "," +
              FormatMilliseconds(result.trigger_to_presenting) +
              // Trailing columns 52..58 are populated host-side from
              // `dumpsys media.metrics`.
              ",,,,,,,");
  }

 private:
  std::mutex mutex_;
  std::unique_ptr<FILE, decltype(&std::fclose)> file_;
  bool write_failed_ = false;
};

// Calls |on_hang| on its own thread if a step started with Begin() has not
// ended with End() within |timeout|. The blocking SbPlayer calls cannot be
// interrupted, so this only makes a stuck step visible while it is stuck.
class Watchdog {
 public:
  using OnHang =
      std::function<void(const IterationResult& result, std::string_view step)>;

  Watchdog(Clock::duration timeout, OnHang on_hang)
      : timeout_(timeout),
        on_hang_(std::move(on_hang)),
        thread_([this] { Run(); }) {}

  ~Watchdog() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped_ = true;
    }
    condition_variable_.notify_all();
    thread_.join();
  }

  // |step| has to outlive the step it names; the callers pass string
  // literals.
  void Begin(const IterationResult& result, std::string_view step) {
    std::lock_guard<std::mutex> lock(mutex_);
    result_ = result;
    step_ = step;
    deadline_ = Clock::now() + timeout_;
    armed_ = true;
    fired_ = false;
    condition_variable_.notify_all();
  }

  // Gives the current step another |timeout|, for steps that are made of many
  // short calls, unless it was already reported as hung.
  void Extend() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (armed_ && !fired_) {
      // The thread re-reads |deadline_| when its current wait ends.
      deadline_ = Clock::now() + timeout_;
    }
  }

  // Returns true if the step was reported as hung.
  bool End() {
    std::lock_guard<std::mutex> lock(mutex_);
    armed_ = false;
    return fired_;
  }

 private:
  void Run() {
    SetCurrentThreadName("watchdog");
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopped_) {
      if (!armed_ || fired_) {
        condition_variable_.wait(lock);
      } else if (Clock::now() < deadline_) {
        condition_variable_.wait_until(lock, deadline_);
      } else {
        fired_ = true;
        on_hang_(result_, step_);
      }
    }
  }

  const Clock::duration timeout_;
  const OnHang on_hang_;

  std::mutex mutex_;
  std::condition_variable condition_variable_;
  bool stopped_ = false;
  bool armed_ = false;
  bool fired_ = false;
  IterationResult result_;
  std::string_view step_;
  Clock::time_point deadline_;

  // Declared last so that the members above are initialized when it starts.
  std::thread thread_;
};

#if defined(__ANDROID__)
std::optional<SurfaceTriggerState> ReadAndroidSurfaceTriggerState() {
  if (!jni_zero::IsVMInitialized()) {
    return std::nullopt;
  }
  JNIEnv* env = jni_zero::AttachCurrentThread();
  if (!env) {
    return std::nullopt;
  }
  static jclass activity_class = nullptr;
  static jmethodID get_state_method = nullptr;
  static bool lookup_attempted = false;
  if (!lookup_attempted) {
    lookup_attempted = true;
    // player_endurance_tests always bundles CobaltTestActivity via
    // //cobalt/android:cobalt_testing_java (jni_zero::GetClass aborts if the
    // class is absent from the APK).
    jni_zero::ScopedJavaLocalRef<jclass> local_class =
        jni_zero::GetClass(env, "dev/cobalt/testing/CobaltTestActivity");
    jmethodID method = env->GetStaticMethodID(local_class.obj(),
                                              "getSurfaceTriggerState", "()[J");
    if (!jni_zero::ClearException(env) && method != nullptr) {
      activity_class =
          static_cast<jclass>(env->NewGlobalRef(local_class.obj()));
      get_state_method = method;
    }
  }
  if (!activity_class || !get_state_method) {
    return std::nullopt;
  }
  jni_zero::ScopedJavaLocalRef<jlongArray> state_array(
      env, static_cast<jlongArray>(
               env->CallStaticObjectMethod(activity_class, get_state_method)));
  if (jni_zero::ClearException(env) || state_array.is_null()) {
    return std::nullopt;
  }
  if (env->GetArrayLength(state_array.obj()) <
      kSurfaceTriggerStateArrayLength) {
    return std::nullopt;
  }
  jlong values[kSurfaceTriggerStateArrayLength] = {};
  env->GetLongArrayRegion(state_array.obj(), 0, kSurfaceTriggerStateArrayLength,
                          values);
  if (jni_zero::ClearException(env)) {
    return std::nullopt;
  }
  return DecodeSurfaceTriggerState(static_cast<int64_t>(values[0]),
                                   static_cast<int64_t>(values[1]),
                                   static_cast<int64_t>(values[2]));
}
#endif

struct StartTriggerWaitResult {
  bool fired = false;
  bool latched = false;
  std::optional<int64_t> return_generation;
  Clock::time_point fired_time;
  Clock::duration wait_duration = Clock::duration::zero();
};

StartTriggerWaitResult WaitForStartTrigger(
    const StartTriggerSpec& spec,
    int timeout_ms,
    int iteration,
    SurfaceReturnTriggerLatch* surface_latch) {
  StartTriggerWaitResult wait_result;
  const Clock::time_point wait_start = Clock::now();
  const Clock::time_point deadline =
      wait_start + std::chrono::milliseconds(timeout_ms);
  const MemoryUsage armed_mem = GetMemoryUsage();
  const std::optional<int64_t> armed_avail = ReadProcMemAvailableKb();

  if (spec.mode == StartTriggerMode::kSurface) {
#if defined(__ANDROID__)
    const std::optional<SurfaceTriggerState> initial_state =
        ReadAndroidSurfaceTriggerState();
    const bool initial_available =
        VideoSurfaceHolder::IsVideoSurfaceAvailable();
    if (initial_state.has_value() && surface_latch != nullptr) {
      surface_latch->BeginWait();
      SB_LOG(INFO) << "Endurance trigger armed (iter=" << iteration
                   << ", mode=" << spec.raw
                   << ", surface_available=" << (initial_available ? 1 : 0)
                   << ", surface_live=" << (initial_state->surface_live ? 1 : 0)
                   << ", return_gen=" << initial_state->return_generation
                   << ", consumed_return_gen="
                   << surface_latch->consumed_generation()
                   << ", rss_kb=" << FormatInteger(armed_mem.rss_kb)
                   << ", mem_available_kb=" << FormatInteger(armed_avail)
                   << ")";
      while (true) {
        // Read CobaltTestActivity state before native VideoSurfaceHolder
        // availability. AOSP SurfaceView dispatches both surfaceCreated() and
        // surfaceDestroyed() in forward registration order (VideoSurfaceView
        // runs first on both), so seeing a new return_generation implies native
        // already has the surface, and if surfaceDestroyed() is in progress
        // between callbacks native has already cleared availability.
        const std::optional<SurfaceTriggerState> state =
            ReadAndroidSurfaceTriggerState();
        const bool available = VideoSurfaceHolder::IsVideoSurfaceAvailable();
        bool just_lost = false;
        if (state.has_value() &&
            surface_latch->Poll(*state, available, &just_lost)) {
          wait_result.fired_time = Clock::now();
          wait_result.fired = true;
          wait_result.latched = surface_latch->latched_on_first_poll();
          wait_result.return_generation = state->return_generation;
          break;
        }
        const Clock::time_point now = Clock::now();
        if (just_lost) {
          SB_LOG(INFO) << "Endurance trigger surface lost (iter=" << iteration
                       << ", elapsed_ms="
                       << FormatMilliseconds(now - wait_start) << ")";
        }
        if (now >= deadline) {
          break;
        }
        const auto poll_step = surface_latch->saw_lost_this_wait()
                                   ? std::chrono::milliseconds(1)
                                   : std::chrono::milliseconds(5);
        const auto remaining = deadline - now;
        std::this_thread::sleep_for(remaining < poll_step ? remaining
                                                          : poll_step);
      }
    } else {
      SB_LOG(INFO) << "Endurance trigger armed (iter=" << iteration
                   << ", mode=" << spec.raw
                   << ", surface_available=" << (initial_available ? 1 : 0)
                   << ", rss_kb=" << FormatInteger(armed_mem.rss_kb)
                   << ", mem_available_kb=" << FormatInteger(armed_avail)
                   << ")";
      SurfaceReturnTriggerTracker tracker;
      while (true) {
        const bool available = VideoSurfaceHolder::IsVideoSurfaceAvailable();
        bool just_lost = false;
        if (tracker.Update(available, &just_lost)) {
          wait_result.fired_time = Clock::now();
          wait_result.fired = true;
          break;
        }
        const Clock::time_point now = Clock::now();
        if (just_lost) {
          SB_LOG(INFO) << "Endurance trigger surface lost (iter=" << iteration
                       << ", elapsed_ms="
                       << FormatMilliseconds(now - wait_start) << ")";
        }
        if (now >= deadline) {
          break;
        }
        const auto poll_step = tracker.saw_lost()
                                   ? std::chrono::milliseconds(1)
                                   : std::chrono::milliseconds(5);
        const auto remaining = deadline - now;
        std::this_thread::sleep_for(remaining < poll_step ? remaining
                                                          : poll_step);
      }
    }
#else
    (void)surface_latch;
#endif
  } else if (spec.mode == StartTriggerMode::kFile) {
    (void)surface_latch;
    SB_LOG(INFO) << "Endurance trigger armed (iter=" << iteration
                 << ", mode=" << spec.raw
                 << ", rss_kb=" << FormatInteger(armed_mem.rss_kb)
                 << ", mem_available_kb=" << FormatInteger(armed_avail) << ")";
    while (true) {
      const FileTriggerPollResult poll =
          PollAndConsumeFileTrigger(spec.file_path);
      if (poll.fired) {
        wait_result.fired_time = Clock::now();
        wait_result.fired = true;
        if (poll.unlink_errno != 0) {
          SB_LOG(WARNING) << "Endurance trigger could not unlink "
                          << spec.file_path << ": "
                          << std::strerror(poll.unlink_errno);
        }
        break;
      }
      const Clock::time_point now = Clock::now();
      if (now >= deadline) {
        break;
      }
      const auto poll_step = std::chrono::milliseconds(1);
      const auto remaining = deadline - now;
      std::this_thread::sleep_for(remaining < poll_step ? remaining
                                                        : poll_step);
    }
  }

  if (wait_result.fired) {
    wait_result.wait_duration = wait_result.fired_time - wait_start;
    std::string extra;
    if (wait_result.return_generation.has_value()) {
      extra = ", latched=" + std::string(wait_result.latched ? "1" : "0") +
              ", return_gen=" + std::to_string(*wait_result.return_generation);
    }
    SB_LOG(INFO) << "Endurance trigger fired (iter=" << iteration
                 << ", mode=" << spec.raw << ", wait_ms="
                 << FormatMilliseconds(wait_result.wait_duration) << extra
                 << ")";
  } else {
    wait_result.wait_duration = Clock::now() - wait_start;
    SB_LOG(ERROR) << "Endurance trigger timeout (iter=" << iteration
                  << ", mode=" << spec.raw << ", wait_ms="
                  << FormatMilliseconds(wait_result.wait_duration) << ")";
  }
  return wait_result;
}

// Repeatedly creates an SbPlayer, prerolls it until it is presenting,
// optionally seeks it --endurance_seeks times (waiting for presenting after
// each seek), optionally plays it for --endurance_playback_ms of wall time,
// and destroys it, writing a CSV row for each iteration. When
// --endurance_video lists multiple comma-separated clips, iteration i uses
// clip i % count.
//
// A failed iteration is recorded and the loop continues, so that rare failures
// can be counted over long runs. The waits on player callbacks are bounded by
// EndurancePlayerDriver::kDefaultTimeout. The blocking calls cannot be
// bounded: each of the create, presenting, seek and destroy steps that takes
// longer than --endurance_hang_timeout_ms gets a row with status create_hung,
// presenting_hung, seek_hung or destroy_hung, written while that step is still
// running, so an iteration can have up to four such rows. The playback phase
// is made of many short calls, so it gets a playback_hung row when one round
// of its feed loop takes that long. If the steps return,
// the iteration runs to its end, its final row records its timings with the
// status of the first stuck step, and the test stops with a failure, as the
// player may have been left in an unknown state. The last row of an iteration
// is the authoritative one.
//
// --endurance_experimental_features=Key1=1,Key2=0 sets Starboard experimental
// features, with the keys defined in
// starboard/shared/starboard/experimental_features.h, for every player the
// test creates. Some features have process-wide effects that cannot be undone
// within a process, so run each feature setting in its own invocation of the
// test. Starboard ignores keys it does not know, so the features are logged and
// written to the CSV, and a misspelled key shows only as a missing effect.
//
// --endurance_max_video_resolution=<width>x<height> sets the players'
// `max_video_resolution` to "width=<width>; height=<height>" through the
// player settings extension, the way the media pipeline passes on a value
// given by the web app. It caps the size the video codec is configured for.
// The test fails on a platform without that setting.
//
// --endurance_feed_first_write_delay_ms=N holds back every sample until N ms
// after each seek, the one that starts a player included, and
// --endurance_feed_samples_per_write=K with
// --endurance_feed_write_interval_ms=M writes at most K samples of a stream
// every M ms, to approximate samples that arrive from a network. K per M ms
// has to exceed the rate at which the clip plays (24 to 30 video frames and
// 43 to 50 audio frames a second for the test clips), or playback starves.
// playback_early_dropped_video_frames is the increase of the dropped frames
// over the first second of the playback phase.
//
// The playback phase (see EndurancePlayerDriver::Play()) restarts the clip
// from 0 whenever it ends, so it can be longer than the clip. A player error
// during it gives the iteration the status playback_error, and a player that
// stops playing or calling back for EndurancePlayerDriver::kDefaultTimeout
// gives it playback_stalled. playback_total_video_frames is the number of
// frames of the clip whose timestamps lie in the media time played, that is
// the frames that were due, and playback_dropped_video_frames is the increase
// during the phase of the dropped frames the platform's video renderer
// reports through SbPlayerGetInfo(). playback_written_video_frames is the
// number of video samples written to the player during the phase, which
// depends on how far ahead the player takes samples and not on how much was
// played.
//
// playback_media_ms / playback_wall_ms is not the rate of the player's clock:
// the wall time includes the restarts and the waits at each end of a pass.
// For the rate, use playback_steady_rate, the slope of media time over wall
// time within the playback_steady_spans spans of uninterrupted playback (see
// EndurancePlayerDriver::PlaybackResult); playback_steady_wall_ms tells how
// much playback it rests on, and playback_steady_max_residual_ms whether the
// clock ran evenly (small) or stalled in mid-playback (large).
// playback_steady_media_ms / playback_steady_wall_ms is the same rate from
// the two ends of the spans only.
//
// startup_cpu_ms, seek_cpu_ms and playback_cpu_ms are the CPU time of this
// process only (all its threads, user and system); divide them by
// startup_wall_ms, seek_wall_ms and playback_wall_ms for a CPU load. Decoders
// that run in other processes, as MediaCodec decoders do on Android, are not
// included. rss_kb and rss_peak_kb
// are VmRSS and VmHWM of this process after the player is destroyed. All of
// these columns are empty where the platform does not provide the value.
// end_epoch_ms is the wall clock when the iteration ended, like start_epoch_ms
// for its start; rows written by the watchdog do not have it.
//
// The CSV starts with comment lines beginning with '#', which readers need to
// skip, followed by a header row. Players may create their decoders after
// reporting kSbPlayerStateInitialized, so compare create_to_presenting_ms
// rather than create_to_initialized_ms across codecs. All clips are loaded
// before the first iteration, so no iteration includes parsing them.
//
// The test is disabled so that it only runs when requested, e.g. on Android TV:
//   out/android-arm_qa/bin/run_player_endurance_tests \
//       --gtest_also_run_disabled_tests \
//       --gtest_filter='SbPlayerEnduranceTest.*' \
//       --endurance_csv=/sdcard/Download/endurance.csv \
//       [--endurance_iterations=20] [--endurance_gap_ms=0] \
//       [--endurance_seeks=0] [--endurance_playback_ms=0] \
//       [--endurance_video=vertical_1080p_24_fps_399_av1.dmp[,clip2.dmp,...]] \
//       [--endurance_audio=beneath_the_canopy_aac_stereo.dmp] \
//       [--endurance_output_mode=punch_out|decode_to_texture] \
//       [--endurance_color_mode=default|hdr10|bt601|abr_bt709_bt601] \
//       [--endurance_hang_timeout_ms=30000] \
//       [--endurance_max_video_resolution=<width>x<height>] \
//       [--endurance_feed_first_write_delay_ms=0] \
//       [--endurance_feed_samples_per_write=0] \
//       [--endurance_feed_write_interval_ms=0] \
//       [--endurance_abort_phase=none|creating|initialized|preroll|seeking|cycle]
//       \
//       [--endurance_abort_delay_ms=0] [--endurance_abort_every=1] \
//       [--endurance_present_timeout_ms=0] [--endurance_abandon_retries=0] \
//       [--endurance_seek_zero_every=0] \
//       [--endurance_memory_ballast_mb=0] \
//       [--endurance_cpu_load_threads=0] [--endurance_cpu_duty_pct=75] \
//       [--endurance_switch_videos=clip1.dmp,clip2.dmp] \
//       [--endurance_switch_every_ms=0] \
//       [--endurance_concurrent_mode=none|holder|overlap] \
//       [--endurance_holder_video=clip.dmp] \
//       [--endurance_holder_recreate_every=0] \
//       [--endurance_overlap_ms=0] \
//       [--endurance_min_presented_ratio=0] \
//       [--endurance_start_trigger=none|surface|file:/abs/path] \
//       [--endurance_trigger_every=0] \
//       [--endurance_trigger_timeout_ms=120000] \
//       [--endurance_experimental_features=Key1=1,Key2=0]
TEST(SbPlayerEnduranceTest, DISABLED_CreateDestroy) {
  EnduranceOptions options;
  const std::string error = ParseOptions(&options);
  ASSERT_TRUE(error.empty()) << error;

#if ENDURANCE_CAN_OVERRIDE_STARBOARD_FEATURES
  // Declared before the players, so that the overrides outlive them.
  features::ScopedFeatureList scoped_starboard_features;
#endif

  const bool has_start_trigger =
      options.start_trigger.mode != StartTriggerMode::kNone;
  std::unique_ptr<FakeGraphicsContextProvider> graphics_provider;
  if (!has_start_trigger) {
    graphics_provider = std::make_unique<FakeGraphicsContextProvider>();
  }
  const size_t helper_count =
      options.concurrent_mode == ConcurrentMode::kOverlap ? 2u : 1u;
  std::vector<std::unique_ptr<EndurancePlayerDriver>> helpers;
  helpers.reserve(helper_count);
  for (size_t h = 0; h < helper_count; ++h) {
    if (has_start_trigger) {
      helpers.push_back(std::make_unique<EndurancePlayerDriver>(
          EndurancePlayerDriver::DeferGraphicsContextProvider{}));
    } else {
      helpers.push_back(
          std::make_unique<EndurancePlayerDriver>(graphics_provider.get()));
    }
  }

  EndurancePlayerDriver::FeedModel feed_model;
  feed_model.first_write_delay =
      std::chrono::milliseconds(options.feed_first_write_delay_ms);
  feed_model.samples_per_write = options.feed_samples_per_write;
  feed_model.write_interval =
      std::chrono::milliseconds(options.feed_write_interval_ms);
  for (auto& slot : helpers) {
    slot->SetColorMetadataMode(options.color_mode);
    slot->SetFeedModel(feed_model);
  }
  if (!options.max_video_resolution.empty()) {
    ASSERT_TRUE(helpers[0]->SetMaxVideoResolution(options.max_video_resolution))
        << "The maximum video resolution cannot be set on this platform";
  }
  const std::string features =
      FormatExperimentalFeatures(options.experimental_features);
  // "SbFeature.<Name>=0|1" entries override Starboard features (such as
  // SbFeature.EnableExoPlayer=1) for the whole test process, for as long as
  // this test runs. All other entries are experimental features.
  constexpr char kSbFeaturePrefix[] = "SbFeature.";
  for (const auto& [key, value] : options.experimental_features) {
    if (key.rfind(kSbFeaturePrefix, 0) != 0) {
      continue;
    }
    const std::string name = key.substr(sizeof(kSbFeaturePrefix) - 1);
    ASSERT_TRUE(!name.empty() && (value == 0 || value == 1))
        << "Malformed Starboard feature override '" << key << "=" << value
        << "' (expected SbFeature.<Name>=0 or 1)";
#if ENDURANCE_CAN_OVERRIDE_STARBOARD_FEATURES
    // IsEnabledByName() SB_CHECKs that the feature exists, so a misspelled
    // name aborts the test here instead of being silently ignored.
    const bool was_enabled = features::FeatureList::IsEnabledByName(name);
    SB_LOG(INFO) << "Endurance Starboard feature " << name << " was "
                 << (was_enabled ? "enabled" : "disabled");
    if (value == 1) {
      scoped_starboard_features.InitAndEnableFeature(name);
    } else {
      scoped_starboard_features.InitAndDisableFeature(name);
    }
    SB_LOG(INFO) << "Endurance Starboard feature override: " << name << "="
                 << value;
#else
    FAIL() << "Starboard feature overrides are not supported on this platform";
#endif
  }
#if ENDURANCE_CAN_OVERRIDE_STARBOARD_FEATURES
  // The Android SbPlayerCreate() silently uses the default player for
  // decode-to-texture output. Refuse such runs, so that results labelled as
  // ExoPlayer never come from the default player.
  if (features::FeatureList::IsEnabledByName("EnableExoPlayer")) {
    ASSERT_NE(options.output_mode, kSbPlayerOutputModeDecodeToTexture)
        << "EnableExoPlayer has no effect on decode-to-texture players";
    ASSERT_NE(options.concurrent_mode, ConcurrentMode::kOverlap)
        << "EnableExoPlayer has no effect on the decode-to-texture players of "
           "--endurance_concurrent_mode=overlap";
  }
#endif
  if (!options.experimental_features.empty()) {
    ASSERT_TRUE(
        helpers[0]->SetExperimentalFeatures(options.experimental_features))
        << "Experimental features are not supported on this platform";
  }
  const std::string effective_holder_video =
      options.concurrent_mode == ConcurrentMode::kHolder
          ? (options.holder_video.empty() ? options.video_files[0]
                                          : options.holder_video)
          : std::string();
  SB_LOG(INFO) << "Endurance experimental features: " << features
               << ", color_mode: " << options.color_mode_name
               << ", concurrent_mode: " << options.concurrent_mode_name
               << ", start_trigger: " << options.start_trigger.raw;

  // An empty name means no audio stream.
  const std::string_view audio_file = options.audio_file;
  std::vector<SbPlayerOutputMode> required_output_modes = {options.output_mode};
  if (options.concurrent_mode == ConcurrentMode::kOverlap) {
    const SbPlayerOutputMode alt_mode =
        options.output_mode == kSbPlayerOutputModeDecodeToTexture
            ? kSbPlayerOutputModePunchOut
            : kSbPlayerOutputModeDecodeToTexture;
    required_output_modes.push_back(alt_mode);
  }

  if (has_start_trigger) {
    // Validate clips one at a time, retaining only lightweight (~1 KB)
    // creation specs and freeing DMP sample buffers before arming the trigger
    // so background waiting RSS stays minimal.
    if (!options.switch_videos.empty()) {
      for (SbPlayerOutputMode mode : required_output_modes) {
        const Result<void> valid = helpers[0]->ValidateVideoSwitchClips(
            audio_file, options.video_files, options.switch_videos, mode,
            /*clear_after_validation=*/true);
        ASSERT_TRUE(valid.has_value()) << valid.error();
      }
      if (options.playback_ms > 0) {
        EndurancePlayerDriver::VideoSwitchConfig switch_config;
        switch_config.video_files = options.switch_videos;
        switch_config.switch_every =
            std::chrono::milliseconds(options.switch_every_ms);
        for (auto& slot : helpers) {
          slot->SetVideoSwitchConfig(switch_config);
        }
      }
    } else {
      for (const std::string& video_file : options.video_files) {
        const Result<void> loaded =
            helpers[0]->LoadDmpFiles(audio_file, video_file);
        ASSERT_TRUE(loaded.has_value()) << loaded.error();
        for (SbPlayerOutputMode mode : required_output_modes) {
          ASSERT_TRUE(helpers[0]->IsOutputModeSupportedForDmpFiles(mode))
              << "Output mode " << OutputModeName(mode)
              << " is not supported for " << video_file;
        }
        helpers[0]->ClearLoadedDmpFiles();
      }
    }
    for (size_t h = 1; h < helpers.size(); ++h) {
      helpers[h]->CopyCachedCreationSpecsFrom(*helpers[0]);
    }
  } else {
    for (auto& slot : helpers) {
      if (!options.switch_videos.empty()) {
        for (SbPlayerOutputMode mode : required_output_modes) {
          const Result<void> valid = slot->ValidateVideoSwitchClips(
              audio_file, options.video_files, options.switch_videos, mode);
          ASSERT_TRUE(valid.has_value()) << valid.error();
        }
        if (options.playback_ms > 0) {
          EndurancePlayerDriver::VideoSwitchConfig switch_config;
          switch_config.video_files = options.switch_videos;
          switch_config.switch_every =
              std::chrono::milliseconds(options.switch_every_ms);
          slot->SetVideoSwitchConfig(switch_config);
        }
      } else {
        for (const std::string& video_file : options.video_files) {
          const Result<void> loaded =
              slot->LoadDmpFiles(audio_file, video_file);
          ASSERT_TRUE(loaded.has_value()) << loaded.error();
          for (SbPlayerOutputMode mode : required_output_modes) {
            ASSERT_TRUE(slot->IsOutputModeSupportedForDmpFiles(mode))
                << "Output mode " << OutputModeName(mode)
                << " is not supported for " << video_file;
          }
        }
      }
    }
  }
  if (!options.switch_videos.empty() && options.playback_ms == 0) {
    SB_LOG(WARNING)
        << "--endurance_switch_videos is set but --endurance_playback_ms=0; "
           "in-player ABR switches only run during the playback phase";
  }

  // Upfront validation of the background holder clip (video-only SDR in
  // decode_to_texture mode) before opening the CSV. Re-apply thread-local
  // experimental features because EndurancePlayerDriver's constructor resets
  // them for the current thread.
  if (options.concurrent_mode == ConcurrentMode::kHolder) {
    EndurancePlayerDriver holder_validator(
        EndurancePlayerDriver::DeferGraphicsContextProvider{});
    if (!options.experimental_features.empty()) {
      ASSERT_TRUE(holder_validator.SetExperimentalFeatures(
          options.experimental_features))
          << "Experimental features are not supported on this platform";
    }
    holder_validator.SetColorMetadataMode(
        EndurancePlayerDriver::ColorMetadataMode::kDefault);
    const Result<void> holder_loaded = holder_validator.LoadDmpFiles(
        /*audio_file=*/{}, effective_holder_video);
    ASSERT_TRUE(holder_loaded.has_value()) << holder_loaded.error();
    ASSERT_TRUE(holder_validator.IsOutputModeSupportedForDmpFiles(
        kSbPlayerOutputModeDecodeToTexture))
        << "Output mode decode_to_texture is not supported for holder clip "
        << effective_holder_video;
  }
  if (has_start_trigger) {
    ReleaseUnusedHeapMemory();
  }

  std::unique_ptr<MemoryBallast> memory_ballast;
  std::unique_ptr<CpuLoadWorkers> cpu_load_workers;
  auto ensure_stress_resources = [&]() {
    if (!memory_ballast && options.memory_ballast_mb > 0) {
      memory_ballast =
          std::make_unique<MemoryBallast>(options.memory_ballast_mb);
      if (memory_ballast->stopped_at_floor()) {
        SB_LOG(WARNING) << "Memory ballast stopped at "
                        << memory_ballast->allocated_mb() << " MiB of "
                        << options.memory_ballast_mb
                        << " MiB to preserve MemAvailable floor ("
                        << FormatInteger(memory_ballast->last_seen_avail_kb())
                        << " kB available, floor "
                        << MemoryBallast::kMemAvailableFloorKb << " kB)";
      } else if (memory_ballast->mmap_errno() != 0) {
        SB_LOG(WARNING) << "Memory ballast mmap failed at "
                        << memory_ballast->allocated_mb() << " MiB: "
                        << std::strerror(memory_ballast->mmap_errno());
      }
      SB_LOG(INFO) << "Memory ballast allocated "
                   << memory_ballast->allocated_mb() << " MiB ("
                   << options.memory_ballast_mb
                   << " MiB requested), MemAvailable="
                   << FormatInteger(ReadProcMemAvailableKb()) << " kB";
    }
    if (!cpu_load_workers && options.cpu_load_threads > 0) {
      cpu_load_workers = std::make_unique<CpuLoadWorkers>(
          options.cpu_load_threads, options.cpu_duty_pct);
    }
  };
  if (!has_start_trigger) {
    ensure_stress_resources();
  }

  FILE* file = std::fopen(options.csv_path.c_str(), "w");
  ASSERT_TRUE(file) << "Cannot open " << options.csv_path << ": "
                    << std::strerror(errno);
  CsvWriter csv(file);

  csv.WriteLine("# start_time: " + FormatLocalTime(WallClock::now()));
  csv.WriteLine("# video: " + options.video_spec);
  csv.WriteLine("# audio: " + (audio_file.empty() ? std::string("none")
                                                  : options.audio_file));
  csv.WriteLine("# output_mode: " + options.output_mode_name);
  csv.WriteLine("# color_mode: " + options.color_mode_name);
  csv.WriteLine("# iterations: " + std::to_string(options.iterations));
  csv.WriteLine("# requested_gap_ms: " + std::to_string(options.gap_ms));
  csv.WriteLine("# seeks_per_iteration: " + std::to_string(options.seeks));
  csv.WriteLine("# playback_ms: " + std::to_string(options.playback_ms));
  csv.WriteLine("# experimental_features: " + features);
  csv.WriteLine("# hang_timeout_ms: " +
                std::to_string(options.hang_timeout_ms));
  csv.WriteLine("# max_video_resolution: " +
                (options.max_video_resolution.empty()
                     ? std::string("none")
                     : options.max_video_resolution));
  csv.WriteLine("# feed_first_write_delay_ms: " +
                std::to_string(options.feed_first_write_delay_ms));
  csv.WriteLine("# feed_samples_per_write: " +
                std::to_string(options.feed_samples_per_write));
  csv.WriteLine("# feed_write_interval_ms: " +
                std::to_string(options.feed_write_interval_ms));
  csv.WriteLine("# abort_phase: " + options.abort_phase_name);
  csv.WriteLine("# abort_delay_ms: " + std::to_string(options.abort_delay_ms));
  csv.WriteLine("# abort_every: " + std::to_string(options.abort_every));
  csv.WriteLine("# present_timeout_ms: " +
                std::to_string(options.present_timeout_ms));
  csv.WriteLine("# abandon_retries: " +
                std::to_string(options.abandon_retries));
  csv.WriteLine("# seek_zero_every: " +
                std::to_string(options.seek_zero_every));
  csv.WriteLine("# memory_ballast_mb: " +
                std::to_string(options.memory_ballast_mb));
  // With a start trigger the ballast is only allocated once the trigger
  // fires, which is after this line is written.
  const bool ballast_deferred =
      has_start_trigger && !memory_ballast && options.memory_ballast_mb > 0;
  csv.WriteLine(
      "# memory_ballast_allocated_mb: " +
      (ballast_deferred
           ? std::string("deferred")
           : std::to_string(memory_ballast ? memory_ballast->allocated_mb()
                                           : 0)));
  csv.WriteLine("# cpu_load_threads: " +
                std::to_string(options.cpu_load_threads));
  csv.WriteLine("# cpu_duty_pct: " + std::to_string(options.cpu_duty_pct));
  csv.WriteLine("# switch_videos: " + (options.switch_videos_spec.empty()
                                           ? std::string("none")
                                           : options.switch_videos_spec));
  csv.WriteLine("# switch_every_ms: " +
                std::to_string(options.switch_every_ms));
  csv.WriteLine("# concurrent_mode: " + options.concurrent_mode_name);
  csv.WriteLine("# holder_video: " + (effective_holder_video.empty()
                                          ? std::string("none")
                                          : effective_holder_video));
  csv.WriteLine("# holder_recreate_every: " +
                std::to_string(options.holder_recreate_every));
  csv.WriteLine("# overlap_ms: " + std::to_string(options.overlap_ms));
  csv.WriteLine("# min_presented_ratio: " +
                FormatCompactDouble(options.min_presented_ratio));
  csv.WriteLine("# start_trigger: " + options.start_trigger.raw);
  csv.WriteLine("# trigger_every: " + std::to_string(options.trigger_every));
  csv.WriteLine("# trigger_timeout_ms: " +
                std::to_string(options.trigger_timeout_ms));
  csv.WriteLine(
      "# gap_ms is measured from the end of the previous iteration's teardown "
      "to this SbPlayerCreate() call.");
  csv.WriteLine(
      "iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,"
      "create_to_initialized_ms,create_to_presenting_ms,seeks_completed,"
      "seek_median_ms,seek_max_ms,destroy_ms,status,error_code,error_message,"
      "startup_wall_ms,startup_cpu_ms,playback_wall_ms,playback_cpu_ms,"
      "playback_media_ms,playback_loops,playback_total_video_frames,"
      "playback_dropped_video_frames,rss_kb,rss_peak_kb,end_epoch_ms,"
      "playback_written_video_frames,playback_steady_media_ms,"
      "playback_steady_wall_ms,playback_steady_spans,"
      "playback_early_dropped_video_frames,playback_steady_rate,"
      "playback_steady_max_residual_ms,seek_wall_ms,seek_cpu_ms,"
      "stress_action,mem_available_kb,playback_video_switches,"
      "concurrent_mode,concurrent_alive,concurrent_overlap_ms,"
      "prev_overlap_destroy_ms,playback_video_frames_due,"
      "playback_video_frames_presented,playback_video_first_frame_only,"
      "playback_video_samples_written,playback_video_samples_consumed,"
      "playback_video_samples_consumed_preroll,trigger_wait_ms,"
      "trigger_to_create_ms,trigger_to_initialized_ms,"
      "trigger_to_presenting_ms,playback_video_frames_rendered,"
      "playback_video_frames_released,playback_video_frames_dropped_codec,"
      "playback_video_output_latency_n,playback_video_output_latency_unknown,"
      "playback_video_output_frames,playback_video_output_source");

  Watchdog watchdog(
      std::chrono::milliseconds(options.hang_timeout_ms),
      [&csv, &options](const IterationResult& result, std::string_view step) {
        SB_LOG(ERROR) << "Endurance iteration " << result.iteration << ": "
                      << step << " has not returned after "
                      << options.hang_timeout_ms << " ms";
        IterationResult hung_result = result;
        hung_result.status = std::string(step) + kStatusHungSuffix;
        csv.WriteRow(hung_result);
      });

  std::unique_ptr<BackgroundHolderPlayer> holder_player;
  auto ensure_graphics_and_holder = [&]() {
    if (!graphics_provider) {
      graphics_provider = std::make_unique<FakeGraphicsContextProvider>();
      for (auto& slot : helpers) {
        slot->SetSharedGraphicsContextProvider(graphics_provider.get());
      }
    }
    if (options.concurrent_mode == ConcurrentMode::kHolder && !holder_player) {
      BackgroundHolderPlayer::Config holder_config;
      holder_config.graphics_provider = graphics_provider.get();
      holder_config.video_file = effective_holder_video;
      holder_config.experimental_features = options.experimental_features;
      holder_config.max_video_resolution = options.max_video_resolution;
      holder_player =
          std::make_unique<BackgroundHolderPlayer>(std::move(holder_config));
    }
  };
  if (!has_start_trigger) {
    ensure_graphics_and_holder();
  }

  const OverlapSchedule overlap_schedule =
      ClassifyOverlapSchedule(options.overlap_ms);
  EndurancePlayerDriver* overlap_prev_slot = nullptr;
  int overlap_prev_iteration = -1;
  SbPlayerOutputMode overlap_prev_output_mode = kSbPlayerOutputModeInvalid;

  std::optional<Clock::time_point> last_teardown_end;
  int failed_iterations = 0;
  StressIterationController stress_controller;
  SurfaceReturnTriggerLatch surface_trigger_latch;

  for (int i = 0; i < options.iterations; ++i) {
    const StressIterationPlan iter_plan = stress_controller.PlanIteration(
        i, options.abort_phase, options.abort_delay_ms, options.abort_every);
    if (i > 0 && options.gap_ms > 0 && !iter_plan.skip_gap) {
      std::this_thread::sleep_for(std::chrono::milliseconds(options.gap_ms));
    }
    const AbortPhase effective_abort = iter_plan.effective_abort;
    const int effective_abort_delay_ms = iter_plan.effective_abort_delay_ms;

    const std::string& video_file =
        options.video_files[i % options.video_files.size()];
    EndurancePlayerDriver& helper = *helpers[i % helpers.size()];
    const SbPlayerOutputMode iter_output_mode =
        ShouldUseDecodeToTextureForIteration(
            options.concurrent_mode,
            options.output_mode == kSbPlayerOutputModeDecodeToTexture, i)
            ? kSbPlayerOutputModeDecodeToTexture
            : kSbPlayerOutputModePunchOut;

    IterationResult result;
    result.iteration = i;
    result.start_time = WallClock::now();
    result.video = video_file;
    result.stress_action = iter_plan.initial_stress_action;
    if (options.concurrent_mode == ConcurrentMode::kHolder) {
      result.concurrent_mode = "holder";
    } else if (options.concurrent_mode == ConcurrentMode::kOverlap) {
      result.concurrent_mode = "overlap";
    }
    // The name of the first step that did not return; always a string literal.
    std::optional<std::string_view> hung_step;
    std::optional<ConcurrentErrorInput> secondary_error;
    std::optional<std::string> playback_video_stall_message;

    const bool arm_trigger = ShouldArmStartTrigger(options.start_trigger.mode,
                                                   options.trigger_every, i);
    std::optional<Clock::time_point> trigger_fired_time;
    if (arm_trigger) {
      // Ensure zero decoders, zero DMP sample buffers, zero memory ballast,
      // and zero CPU load workers are held while waiting in the background.
      if (overlap_prev_slot != nullptr &&
          SbPlayerIsValid(overlap_prev_slot->GetPlayer())) {
        overlap_prev_slot->DestroyPlayer();
        overlap_prev_slot = nullptr;
      }
      if (holder_player && holder_player->IsAlive()) {
        holder_player->Stop(i);
      }
      memory_ballast.reset();
      cpu_load_workers.reset();
      for (auto& slot : helpers) {
        slot->ClearLoadedDmpFiles();
      }
      ReleaseUnusedHeapMemory();

      const StartTriggerWaitResult trigger_wait =
          WaitForStartTrigger(options.start_trigger, options.trigger_timeout_ms,
                              i, &surface_trigger_latch);
      result.trigger_wait = trigger_wait.wait_duration;
      if (!trigger_wait.fired) {
        result.status = kStatusTriggerTimeout;
        result.has_error = true;
        result.error_message = "start trigger timed out after " +
                               std::to_string(options.trigger_timeout_ms) +
                               " ms";
        result.memory = GetMemoryUsage();
        result.mem_available_kb = ReadProcMemAvailableKb();
        result.end_time = WallClock::now();
        ++failed_iterations;
        csv.WriteRow(result);
        SB_LOG(INFO) << "Endurance iteration " << i << " (" << video_file
                     << "): " << result.status;
        ADD_FAILURE() << "Iteration " << i << ": start trigger timed out after "
                      << options.trigger_timeout_ms << " ms, stopping";
        break;
      }
      trigger_fired_time = trigger_wait.fired_time;
      ensure_graphics_and_holder();
      ensure_stress_resources();
    } else if (options.start_trigger.mode == StartTriggerMode::kSurface) {
#if defined(__ANDROID__)
      // With --trigger-every N > 1, consume any surface return that happened
      // during earlier unarmed iterations so it does not trigger iteration N
      // immediately; a return arriving during iteration N-1's playback or
      // teardown still latches when iteration N arms.
      if (const std::optional<SurfaceTriggerState> state =
              ReadAndroidSurfaceTriggerState()) {
        surface_trigger_latch.SyncGeneration(state->return_generation);
      }
#endif
    }

    if (holder_player) {
      if (i == 0 || arm_trigger) {
        watchdog.Begin(result, "holder_create");
        holder_player->Start(i);
        if (watchdog.End()) {
          hung_step = "holder_create";
        }
      } else if (ShouldRecreateHolder(options.holder_recreate_every, i)) {
        result.concurrent_mode = "holder_recreated";
        SB_LOG(INFO) << "Endurance concurrent holder recreating (id=holder, "
                     << "iter=" << i << ")";
        watchdog.Begin(result, "holder_destroy");
        if (auto stop_fail = holder_player->Stop(i)) {
          AppendSecondaryError(
              &secondary_error,
              ConcurrentErrorInput{"holder", stop_fail->error_code,
                                   stop_fail->message});
        }
        if (watchdog.End() && !hung_step) {
          hung_step = "holder_destroy";
        }
        if (!hung_step) {
          watchdog.Begin(result, "holder_create");
          holder_player->Start(i);
          if (watchdog.End() && !hung_step) {
            hung_step = "holder_create";
          }
        }
      } else if (!holder_player->IsAlive()) {
        // Drain any failure recorded between iterations (e.g. during gap_ms)
        // before starting a fresh holder generation so both errors are kept.
        if (auto prior_fail = holder_player->TakeFailure()) {
          AppendSecondaryError(
              &secondary_error,
              ConcurrentErrorInput{"holder", prior_fail->error_code,
                                   prior_fail->message});
        }
        result.concurrent_mode = "holder_restarted";
        SB_LOG(INFO) << "Endurance concurrent holder restarting after error "
                     << "(id=holder, iter=" << i << ")";
        watchdog.Begin(result, "holder_create");
        holder_player->Start(i);
        if (watchdog.End() && !hung_step) {
          hung_step = "holder_create";
        }
      }
      // Always drain pending_failure_ so errors never leak to iteration i+1.
      if (auto start_fail = holder_player->TakeFailure()) {
        AppendSecondaryError(
            &secondary_error,
            ConcurrentErrorInput{"holder", start_fail->error_code,
                                 start_fail->message});
      }
    }

    ActiveOverlapTeardown overlap_teardown;
    std::optional<Clock::duration> prev_overlap_destroy_duration;
    bool overlap_had_prev = (overlap_prev_slot != nullptr);

    if (overlap_had_prev && overlap_schedule.concurrent_destroy) {
      SbPlayer prev_player = overlap_prev_slot->DetachPlayer();
      overlap_teardown.active = SbPlayerIsValid(prev_player);
      overlap_teardown.prev_iteration = overlap_prev_iteration;
      overlap_teardown.prev_output_mode = overlap_prev_output_mode;
      overlap_teardown.prev_helper = overlap_prev_slot;
      overlap_prev_slot = nullptr;
      if (overlap_teardown.active) {
        overlap_teardown.thread =
            std::thread([&overlap_teardown, prev_player, i] {
              // Detach from ART JVM before exit (SbPlayerDestroy attaches JNI).
              ScopedThreadTerminator thread_terminator;
              SetCurrentThreadName("overlap_destroy");
              SB_LOG(INFO) << "Endurance concurrent overlap player destroying "
                           << "concurrently (id=prev_overlap, prev_iter="
                           << overlap_teardown.prev_iteration << ", iter=" << i
                           << ", output_mode="
                           << OutputModeName(overlap_teardown.prev_output_mode)
                           << ")";
              // Record destroy_start BEFORE signalling started so
              // destroy_start <= times.create_start is guaranteed and
              // concurrent_overlap_ms can never exceed prev_overlap_destroy_ms.
              overlap_teardown.destroy_start = Clock::now();
              {
                std::lock_guard<std::mutex> lock(overlap_teardown.start_mutex);
                overlap_teardown.started = true;
              }
              overlap_teardown.start_cv.notify_all();
              SbPlayerDestroy(prev_player);
              overlap_teardown.destroy_end = Clock::now();
              SB_LOG(INFO) << "Endurance concurrent overlap player destroyed "
                           << "concurrently (id=prev_overlap, prev_iter="
                           << overlap_teardown.prev_iteration << ", iter=" << i
                           << ", destroy_ms="
                           << FormatMilliseconds(overlap_teardown.destroy_end -
                                                 overlap_teardown.destroy_start)
                           << ")";
            });
        std::unique_lock<std::mutex> lock(overlap_teardown.start_mutex);
        overlap_teardown.start_cv.wait(
            lock, [&overlap_teardown] { return overlap_teardown.started; });
        if (overlap_schedule.pre_create_delay_ms > 0) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(overlap_schedule.pre_create_delay_ms));
        }
      }
    }

    EndurancePlayerDriver::InitializeTimes times;
    const Clock::time_point startup_start = Clock::now();
    const std::optional<Clock::duration> startup_cpu_start =
        GetProcessCpuTime();
    if (!startup_cpu_start) {
      result.seek_cpu = std::nullopt;
    }

    // Keep the per-step no-progress stall timeout fixed at kDefaultTimeout
    // (5 s) so silent player/codec hangs still fail as *_failed even when
    // --endurance_present_timeout_ms >= 5000; hard_deadline bounds total wall
    // time across paced writes.
    const Clock::duration phase_stall_timeout =
        EndurancePlayerDriver::kDefaultTimeout;
    std::optional<Clock::time_point> startup_hard_deadline;
    bool reached_presenting = false;
    bool deferred_load_failed = false;
    std::optional<std::string> deferred_load_error_message;

    if (!hung_step) {
      watchdog.Begin(result, "create");
      EndurancePlayerDriver::PhaseResult init_phase_result =
          helper.CreatePlayerOnly(audio_file, video_file, iter_output_mode,
                                  /*defer_sample_load=*/arm_trigger);
      times = helper.initialize_times();
      if (options.concurrent_mode == ConcurrentMode::kOverlap &&
          init_phase_result == EndurancePlayerDriver::PhaseResult::kOk) {
        std::optional<Clock::duration> create_dur;
        if (times.created) {
          create_dur = *times.created - times.create_start;
        }
        SB_LOG(INFO) << "Endurance concurrent overlap player created (id=main, "
                     << "iter=" << i
                     << ", output_mode=" << OutputModeName(iter_output_mode)
                     << ", video=" << video_file
                     << ", create_ms=" << FormatMilliseconds(create_dur) << ")";
      }
      if (options.present_timeout_ms > 0 &&
          times.create_start != Clock::time_point()) {
        startup_hard_deadline =
            times.create_start +
            std::chrono::milliseconds(options.present_timeout_ms);
      }
      if (init_phase_result == EndurancePlayerDriver::PhaseResult::kOk &&
          effective_abort != AbortPhase::kCreating) {
        if (arm_trigger) {
          if (Result<void> loaded = helper.EnsureDmpFilesLoadedForActivePlayer(
                  audio_file, video_file);
              !loaded) {
            SB_LOG(ERROR) << loaded.error();
            deferred_load_failed = true;
            deferred_load_error_message = std::move(loaded.error());
            init_phase_result = EndurancePlayerDriver::PhaseResult::kFailed;
          }
        }
        if (init_phase_result == EndurancePlayerDriver::PhaseResult::kOk) {
          init_phase_result = helper.WaitInitializedAndStartZeroSeek(
              phase_stall_timeout, startup_hard_deadline);
          times = helper.initialize_times();
        }
      }
      if (watchdog.End()) {
        hung_step = "create";
      }

      if (last_teardown_end && times.create_start != Clock::time_point()) {
        result.gap = times.create_start - *last_teardown_end;
      }
      if (trigger_fired_time && times.create_start != Clock::time_point()) {
        result.trigger_to_create = times.create_start - *trigger_fired_time;
      }
      if (times.created) {
        result.create = *times.created - times.create_start;
      }
      if (times.initialized) {
        result.create_to_initialized = *times.initialized - times.create_start;
        if (trigger_fired_time) {
          result.trigger_to_initialized =
              *times.initialized - *trigger_fired_time;
        }
      }

      if (init_phase_result == EndurancePlayerDriver::PhaseResult::kOk) {
        if (effective_abort == AbortPhase::kCreating) {
          if (!hung_step && effective_abort_delay_ms > 0) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(effective_abort_delay_ms));
          }
          result.status = kStatusAbortedCreating;
        } else if (effective_abort == AbortPhase::kInitialized) {
          if (!hung_step && effective_abort_delay_ms > 0) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(effective_abort_delay_ms));
          }
          result.status = kStatusAbortedInitialized;
        } else if (effective_abort == AbortPhase::kPreroll) {
          watchdog.Begin(result, "presenting");
          const EndurancePlayerDriver::PhaseResult preroll_result =
              helper.FeedFirstBatchOnly(phase_stall_timeout,
                                        startup_hard_deadline);
          if (watchdog.End() && !hung_step) {
            hung_step = "presenting";
          }
          if (preroll_result == EndurancePlayerDriver::PhaseResult::kOk) {
            if (!hung_step && effective_abort_delay_ms > 0) {
              std::this_thread::sleep_for(
                  std::chrono::milliseconds(effective_abort_delay_ms));
            }
            result.status = kStatusAbortedPreroll;
          } else if (preroll_result ==
                     EndurancePlayerDriver::PhaseResult::kDeadlineExceeded) {
            result.status = kStatusAbandoned;
            result.stress_action = kActionAbandonTimeout;
          } else {
            result.status = kStatusPresentingFailed;
          }
        } else {
          Clock::time_point presenting_time;
          watchdog.Begin(result, "presenting");
          const EndurancePlayerDriver::FeedResult present_result =
              helper.FeedUntilPresentingWithDeadline(phase_stall_timeout,
                                                     startup_hard_deadline);
          if (present_result ==
              EndurancePlayerDriver::FeedResult::kPresenting) {
            presenting_time = helper.GetPresentingTime();
          }
          if (watchdog.End() && !hung_step) {
            hung_step = "presenting";
          }
          if (present_result ==
              EndurancePlayerDriver::FeedResult::kPresenting) {
            const std::optional<Clock::duration> startup_cpu_end =
                GetProcessCpuTime();
            result.startup_wall = Clock::now() - startup_start;
            if (startup_cpu_start && startup_cpu_end) {
              result.startup_cpu = *startup_cpu_end - *startup_cpu_start;
            }
            result.create_to_presenting = presenting_time - times.create_start;
            if (trigger_fired_time) {
              result.trigger_to_presenting =
                  presenting_time - *trigger_fired_time;
            }
            reached_presenting = true;
          } else if (present_result ==
                     EndurancePlayerDriver::FeedResult::kDeadlineExceeded) {
            result.status = kStatusAbandoned;
            result.stress_action = kActionAbandonTimeout;
          } else {
            result.status = kStatusPresentingFailed;
          }
        }
      } else if (init_phase_result ==
                 EndurancePlayerDriver::PhaseResult::kDeadlineExceeded) {
        result.status = kStatusAbandoned;
        result.stress_action = kActionAbandonTimeout;
      } else {
        if (init_phase_result ==
            EndurancePlayerDriver::PhaseResult::kOutputModeNotSupported) {
          result.status = kStatusOutputModeNotSupported;
        } else if (deferred_load_failed ||
                   times.create_start == Clock::time_point()) {
          result.status = kStatusLoadFailed;
        } else if (!times.created) {
          result.status = kStatusCreateFailed;
        } else {
          result.status = kStatusInitializeFailed;
        }
      }
    }

    // Finalize the overlapping previous player (if any) once the new player
    // has finished startup/presenting (or aborted/failed), before seeks and
    // playback run and strictly before iteration i+1 can reuse the surface.
    if (options.concurrent_mode == ConcurrentMode::kOverlap) {
      if (overlap_teardown.active) {
        watchdog.Begin(result, "overlap_destroy");
        overlap_teardown.JoinIfNeeded();
        if (watchdog.End() && !hung_step) {
          hung_step = "overlap_destroy";
        }
        prev_overlap_destroy_duration =
            overlap_teardown.destroy_end - overlap_teardown.destroy_start;
        if (times.create_start != Clock::time_point()) {
          const Clock::time_point overlap_begin =
              std::max(times.create_start, overlap_teardown.destroy_start);
          if (overlap_teardown.destroy_end > overlap_begin) {
            result.concurrent_alive = 1;
            result.concurrent_overlap =
                overlap_teardown.destroy_end - overlap_begin;
          } else {
            result.concurrent_alive = 0;
          }
        } else {
          result.concurrent_alive = 0;
        }
        if (auto prev_err = overlap_teardown.prev_helper->GetPlayerError()) {
          secondary_error = ConcurrentErrorInput{
              "prev_overlap", static_cast<int>(prev_err->error),
              prev_err->message};
        }
      } else if (overlap_prev_slot != nullptr) {
        if (!hung_step && overlap_schedule.post_present_hold_ms > 0) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(overlap_schedule.post_present_hold_ms));
        }
        watchdog.Begin(result, "overlap_destroy");
        const Clock::time_point prev_destroy_start = Clock::now();
        overlap_prev_slot->DestroyPlayer();
        const Clock::time_point prev_destroy_end = Clock::now();
        if (watchdog.End() && !hung_step) {
          hung_step = "overlap_destroy";
        }
        prev_overlap_destroy_duration = prev_destroy_end - prev_destroy_start;
        const Clock::time_point overlap_start =
            times.create_start != Clock::time_point() ? times.create_start
                                                      : startup_start;
        if (prev_destroy_end > overlap_start) {
          result.concurrent_alive = 1;
          result.concurrent_overlap = prev_destroy_end - overlap_start;
        } else {
          result.concurrent_alive = 0;
        }
        SB_LOG(INFO) << "Endurance concurrent overlap player destroyed "
                     << "(id=prev_overlap, prev_iter=" << overlap_prev_iteration
                     << ", iter=" << i << ", output_mode="
                     << OutputModeName(overlap_prev_output_mode)
                     << ", overlap_ms="
                     << FormatMilliseconds(result.concurrent_overlap)
                     << ", destroy_ms="
                     << FormatMilliseconds(prev_overlap_destroy_duration)
                     << ")";
        if (auto prev_err = overlap_prev_slot->GetPlayerError()) {
          secondary_error = ConcurrentErrorInput{
              "prev_overlap", static_cast<int>(prev_err->error),
              prev_err->message};
        }
        overlap_prev_slot = nullptr;
      } else {
        result.concurrent_alive = 0;
      }
    }

    if (!hung_step && reached_presenting) {
      if (effective_abort == AbortPhase::kSeeking) {
        const Clock::time_point seek_phase_start = Clock::now();
        const std::optional<Clock::duration> seek_cpu_start =
            GetProcessCpuTime();
        const std::chrono::microseconds clip_duration = helper.GetDuration();
        const bool force_zero_seek =
            ShouldForceZeroSeek(options.seek_zero_every, i, 0);
        const std::chrono::microseconds seek_target =
            force_zero_seek ? std::chrono::microseconds::zero()
                            : ChooseSeekTarget(clip_duration, 0);
        watchdog.Begin(result, "seek");
        const int ticket = helper.PrepareSeek(seek_target);
        const Clock::time_point seek_start = Clock::now();
        SbPlayerSeek(helper.GetPlayer(), seek_target.count(), ticket);
        std::optional<Clock::time_point> seek_hard_deadline;
        if (options.present_timeout_ms > 0) {
          seek_hard_deadline = seek_start + std::chrono::milliseconds(
                                                options.present_timeout_ms);
        }
        const EndurancePlayerDriver::PhaseResult seek_batch_result =
            helper.FeedFirstBatchOnly(phase_stall_timeout, seek_hard_deadline);
        if (watchdog.End() && !hung_step) {
          hung_step = "seek";
        }
        const std::optional<Clock::duration> seek_cpu_end = GetProcessCpuTime();
        result.seek_wall = Clock::now() - seek_phase_start;
        if (seek_cpu_start && seek_cpu_end) {
          result.seek_cpu = *seek_cpu_end - *seek_cpu_start;
        } else {
          result.seek_cpu = std::nullopt;
        }
        if (seek_batch_result == EndurancePlayerDriver::PhaseResult::kOk) {
          if (!hung_step && effective_abort_delay_ms > 0) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(effective_abort_delay_ms));
          }
          result.status = kStatusAbortedSeeking;
        } else if (seek_batch_result ==
                   EndurancePlayerDriver::PhaseResult::kDeadlineExceeded) {
          result.status = kStatusSeekAbandoned;
          result.stress_action = kActionAbandonTimeout;
        } else {
          result.status = kStatusSeekFailed;
        }
      } else if (options.seeks > 0 ||
                 ShouldForceZeroSeek(options.seek_zero_every, i, 0)) {
        const int planned_seeks = options.seeks > 0 ? options.seeks : 1;
        const Clock::time_point seek_phase_start = Clock::now();
        const std::optional<Clock::duration> seek_cpu_start =
            GetProcessCpuTime();
        const std::chrono::microseconds clip_duration = helper.GetDuration();
        std::vector<Clock::duration> seek_durations;
        seek_durations.reserve(planned_seeks);
        for (int s = 0; s < planned_seeks; ++s) {
          const bool force_zero_seek =
              ShouldForceZeroSeek(options.seek_zero_every, i, s);
          if (force_zero_seek && result.stress_action.empty()) {
            result.stress_action = kActionSeekZero;
          }
          const std::chrono::microseconds seek_target =
              force_zero_seek ? std::chrono::microseconds::zero()
                              : ChooseSeekTarget(clip_duration, s);
          watchdog.Begin(result, "seek");
          const int ticket = helper.PrepareSeek(seek_target);
          const Clock::time_point seek_start = Clock::now();
          SbPlayerSeek(helper.GetPlayer(), seek_target.count(), ticket);
          std::optional<Clock::time_point> seek_hard_deadline;
          if (options.present_timeout_ms > 0) {
            seek_hard_deadline = seek_start + std::chrono::milliseconds(
                                                  options.present_timeout_ms);
          }
          Clock::time_point seek_presenting_time;
          const EndurancePlayerDriver::FeedResult seek_result =
              helper.FeedUntilPresentingWithDeadline(phase_stall_timeout,
                                                     seek_hard_deadline);
          if (seek_result == EndurancePlayerDriver::FeedResult::kPresenting) {
            seek_presenting_time = helper.GetPresentingTime();
          }
          const bool seek_hung = watchdog.End();
          if (seek_hung && !hung_step) {
            hung_step = "seek";
          }
          if (seek_result ==
              EndurancePlayerDriver::FeedResult::kDeadlineExceeded) {
            result.status = kStatusSeekAbandoned;
            result.stress_action = kActionAbandonTimeout;
            break;
          }
          if (seek_result != EndurancePlayerDriver::FeedResult::kPresenting) {
            result.status = kStatusSeekFailed;
            break;
          }
          seek_durations.push_back(seek_presenting_time - seek_start);
          UpdateSeekStats(seek_durations, &result);
          if (seek_hung) {
            break;
          }
        }
        const std::optional<Clock::duration> seek_cpu_end = GetProcessCpuTime();
        result.seek_wall = Clock::now() - seek_phase_start;
        if (seek_cpu_start && seek_cpu_end) {
          result.seek_cpu = *seek_cpu_end - *seek_cpu_start;
        } else {
          result.seek_cpu = std::nullopt;
        }
      }
      if (!hung_step && result.status == kStatusOk && options.playback_ms > 0) {
        const std::optional<Clock::duration> playback_cpu_start =
            GetProcessCpuTime();
        watchdog.Begin(result, "playback");
        const EndurancePlayerDriver::PlaybackResult playback =
            helper.Play(std::chrono::milliseconds(options.playback_ms),
                        [&watchdog] { watchdog.Extend(); });
        if (watchdog.End()) {
          hung_step = "playback";
        }
        const std::optional<Clock::duration> playback_cpu_end =
            GetProcessCpuTime();
        result.playback_wall = playback.wall;
        if (playback_cpu_start && playback_cpu_end) {
          result.playback_cpu = *playback_cpu_end - *playback_cpu_start;
        }
        result.playback_media = playback.media_advanced;
        result.playback_loops = playback.loops;
        result.playback_total_video_frames = playback.total_video_frames;
        result.playback_dropped_video_frames = playback.dropped_video_frames;
        result.playback_written_video_frames = playback.written_video_frames;
        result.playback_steady_media = playback.steady_media;
        result.playback_steady_wall = playback.steady_wall;
        result.playback_steady_spans = playback.steady_spans;
        result.playback_early_dropped_video_frames =
            playback.early_dropped_video_frames;
        result.playback_steady_rate = playback.steady_rate;
        if (playback.steady_rate) {
          result.playback_steady_max_residual = playback.steady_max_residual;
        }
        result.playback_video_switches = playback.video_switches;
        if (playback.has_video) {
          const VideoPlaybackProgress progress = EvaluateVideoPlaybackProgress(
              playback.total_video_frames, playback.pass_written_video_frames,
              playback.consumed_video_frames_preroll,
              playback.consumed_video_frames_play,
              playback.effective_consumed_video_frames,
              playback.dropped_video_frames, options.min_presented_ratio);
          result.playback_video_frames_due = progress.frames_due;
          result.playback_video_frames_presented = progress.frames_presented;
          result.playback_video_first_frame_only =
              progress.first_frame_only ? 1 : 0;
          result.playback_video_samples_written = progress.frames_written;
          result.playback_video_samples_consumed = progress.frames_consumed;
          result.playback_video_samples_consumed_preroll =
              progress.frames_consumed_preroll;
          if (playback.status == EndurancePlayerDriver::PlaybackStatus::kOk &&
              progress.stalled) {
            result.status = kStatusPlaybackVideoStalled;
            playback_video_stall_message =
                FormatVideoStallMessage(progress, options.min_presented_ratio);
            SB_LOG(ERROR) << "Endurance iteration " << i << ": "
                          << *playback_video_stall_message;
          }
        }
        if (playback.status == EndurancePlayerDriver::PlaybackStatus::kError) {
          result.status = kStatusPlaybackError;
        } else if (playback.status ==
                   EndurancePlayerDriver::PlaybackStatus::kStalled) {
          result.status = kStatusPlaybackStalled;
        }
      }
    }

    auto main_player_error = helper.GetPlayerError();
    const bool next_iter_has_trigger =
        (i + 1 < options.iterations) &&
        ShouldArmStartTrigger(options.start_trigger.mode, options.trigger_every,
                              i + 1);
    const bool defer_curr_for_overlap =
        options.concurrent_mode == ConcurrentMode::kOverlap &&
        (i + 1 < options.iterations) && !next_iter_has_trigger && !hung_step &&
        !main_player_error.has_value() &&
        (result.status == kStatusOk || IsExpectedStressStatus(result.status)) &&
        SbPlayerIsValid(helper.GetPlayer());

    // Record player i-1's overlapped teardown duration in its own trailing
    // column so destroy_ms stays strictly for iteration i's own player and no
    // destroy duration is shifted or dropped on final/failed iterations.
    result.prev_overlap_destroy = prev_overlap_destroy_duration;

    Clock::time_point main_phase_end = Clock::now();
    if (defer_curr_for_overlap) {
      overlap_prev_slot = &helper;
      overlap_prev_iteration = i;
      overlap_prev_output_mode = iter_output_mode;
      last_teardown_end.reset();
      SB_LOG(INFO) << "Endurance concurrent overlap player kept alive "
                   << "(id=main, iter=" << i
                   << ", output_mode=" << OutputModeName(iter_output_mode)
                   << ", video=" << video_file << ")";
    } else if (SbPlayerIsValid(helper.GetPlayer())) {
      watchdog.Begin(result, "destroy");
      const Clock::time_point destroy_start = Clock::now();
      helper.DestroyPlayer();
      main_phase_end = Clock::now();
      last_teardown_end = main_phase_end;
      result.destroy = main_phase_end - destroy_start;
      if (watchdog.End() && !hung_step) {
        hung_step = "destroy";
      }
      if (!main_player_error) {
        main_player_error = helper.GetPlayerError();
      }
    } else {
      main_phase_end = Clock::now();
      last_teardown_end = main_phase_end;
    }

    if (holder_player) {
      const BackgroundHolderPlayer::AliveWindow holder_window =
          holder_player->GetAliveWindow();
      if (holder_window.ever_alive &&
          times.create_start != Clock::time_point()) {
        const Clock::time_point overlap_begin =
            std::max(times.create_start, holder_window.start);
        const Clock::time_point overlap_end =
            holder_window.end ? std::min(main_phase_end, *holder_window.end)
                              : main_phase_end;
        if (overlap_end > overlap_begin) {
          result.concurrent_alive = 1;
          result.concurrent_overlap = overlap_end - overlap_begin;
        } else {
          result.concurrent_alive = 0;
        }
      } else {
        result.concurrent_alive = 0;
      }
      // Always drain pending_failure_ so errors never leak to iteration i+1.
      if (auto holder_fail = holder_player->TakeFailure()) {
        AppendSecondaryError(
            &secondary_error,
            ConcurrentErrorInput{"holder", holder_fail->error_code,
                                 holder_fail->message});
      }
    }

    result.memory = GetMemoryUsage();
    result.mem_available_kb = ReadProcMemAvailableKb();
    const int shed_mb =
        memory_ballast ? memory_ballast->Maintain(result.mem_available_kb) : 0;
    if (shed_mb > 0) {
      SB_LOG(WARNING) << "Memory ballast shed " << shed_mb << " MiB (now "
                      << memory_ballast->allocated_mb()
                      << " MiB) to preserve MemAvailable floor ("
                      << FormatInteger(result.mem_available_kb)
                      << " kB before shed, floor "
                      << MemoryBallast::kMemAvailableFloorKb << " kB)";
    }

    // Stop the background holder on the final iteration (or before an upcoming
    // start trigger so no decoder stays alive while waiting in the background)
    // under the watchdog before writing the CSV row so any teardown error or
    // hang is captured in results.csv instead of after the loop.
    if (holder_player &&
        (i + 1 == options.iterations || next_iter_has_trigger) && !hung_step) {
      watchdog.Begin(result, "holder_destroy");
      if (auto stop_fail = holder_player->Stop(i)) {
        AppendSecondaryError(
            &secondary_error,
            ConcurrentErrorInput{"holder", stop_fail->error_code,
                                 stop_fail->message});
      }
      if (watchdog.End() && !hung_step) {
        hung_step = "holder_destroy";
      }
    }

    std::optional<ConcurrentErrorInput> main_error_input;
    if (main_player_error) {
      std::string main_msg = main_player_error->message;
      if (deferred_load_error_message) {
        if (!main_msg.empty()) {
          main_msg += "; ";
        }
        main_msg += *deferred_load_error_message;
      }
      if (playback_video_stall_message) {
        if (!main_msg.empty()) {
          main_msg += "; ";
        }
        main_msg += *playback_video_stall_message;
      }
      main_error_input = ConcurrentErrorInput{
          "main", static_cast<int>(main_player_error->error),
          std::move(main_msg)};
    } else if (deferred_load_error_message) {
      main_error_input = ConcurrentErrorInput{"main", std::nullopt,
                                              *deferred_load_error_message};
    } else if (playback_video_stall_message) {
      main_error_input = ConcurrentErrorInput{"main", std::nullopt,
                                              *playback_video_stall_message};
    }
    const MergedConcurrentError merged_error = MergeConcurrentPlayerErrors(
        options.concurrent_mode != ConcurrentMode::kNone, main_error_input,
        secondary_error);
    result.has_error = merged_error.has_error;
    result.error_code = merged_error.error_code;
    result.error_message = merged_error.message;
    const bool main_error_is_surface_lost =
        main_player_error.has_value() &&
        IsSurfaceLostErrorMessage(main_player_error->message);
    // The previous player of overlap mode loses the video surface as the main
    // player does when the test activity goes to the background. In overlap
    // mode |secondary_error| is the error of that one player.
    const bool secondary_error_is_surface_lost =
        options.concurrent_mode == ConcurrentMode::kOverlap &&
        secondary_error.has_value() &&
        IsSurfaceLostErrorMessage(secondary_error->message);
    result.status = ResolveConcurrentIterationStatus(
        result.status, main_player_error.has_value(),
        times.initialized.has_value(), secondary_error.has_value(),
        options.concurrent_mode, hung_step, main_error_is_surface_lost,
        secondary_error_is_surface_lost);

    const bool is_expected_stress = IsExpectedStressStatus(result.status);
    if (result.status != kStatusOk && !is_expected_stress) {
      ++failed_iterations;
    }
    stress_controller.OnIterationEnd(result.status, iter_plan.in_retry_burst,
                                     options.abandon_retries);

    result.end_time = WallClock::now();
    csv.WriteRow(result);
    SB_LOG(INFO) << "Endurance iteration " << i << " (" << video_file
                 << "): " << result.status;

    if (hung_step) {
      ADD_FAILURE() << "Iteration " << i << ": " << *hung_step
                    << " took longer than " << options.hang_timeout_ms
                    << " ms, stopping";
      break;
    }
  }

  if (overlap_prev_slot != nullptr &&
      SbPlayerIsValid(overlap_prev_slot->GetPlayer())) {
    const Clock::time_point cleanup_start = Clock::now();
    overlap_prev_slot->DestroyPlayer();
    const Clock::time_point cleanup_end = Clock::now();
    SB_LOG(INFO) << "Endurance concurrent overlap player cleaned up "
                 << "(id=prev_overlap, prev_iter=" << overlap_prev_iteration
                 << ", destroy_ms="
                 << FormatMilliseconds(cleanup_end - cleanup_start) << ")";
    if (auto err = overlap_prev_slot->GetPlayerError()) {
      if (IsSurfaceLostErrorMessage(err->message)) {
        SB_LOG(INFO) << "Endurance concurrent overlap player lost the video "
                     << "surface (id=prev_overlap): " << err->message;
      } else {
        ADD_FAILURE() << "Concurrent overlap teardown error (id=prev_overlap, "
                      << "code=" << err->error << "): " << err->message;
      }
    }
    overlap_prev_slot = nullptr;
  }
  if (holder_player) {
    if (auto stop_fail = holder_player->Stop(options.iterations)) {
      ADD_FAILURE() << "Concurrent holder teardown error (id=holder): "
                    << stop_fail->message;
    }
  }

  EXPECT_EQ(failed_iterations, 0)
      << failed_iterations << " of " << options.iterations
      << " iterations failed, see " << options.csv_path;
  EXPECT_FALSE(csv.write_failed())
      << "Rows are missing from " << options.csv_path;
}

// Shorthand for the media times of the test below.
constexpr std::chrono::microseconds Us(int64_t value) {
  return std::chrono::microseconds(value);
}

TEST(SbPlayerEnduranceTest, DISABLED_StressModesRegressionTest) {
  // F3: ShouldForceZeroSeek gates on iteration index and first seek only.
  for (int i = 0; i < 12; ++i) {
    EXPECT_EQ(ShouldForceZeroSeek(5, i, 0), (i % 5) == 0);
    EXPECT_FALSE(ShouldForceZeroSeek(5, i, 1));
    EXPECT_FALSE(ShouldForceZeroSeek(0, i, 0));
  }

  // F4: Retry burst always forces 0 ms gap after abandoned/seek_abandoned,
  // suppresses mid-phase aborts during retries, and clears burst on ok.
  {
    StressIterationController ctrl;
    auto p0 = ctrl.PlanIteration(0, AbortPhase::kPreroll, 10, 1);
    EXPECT_FALSE(p0.in_retry_burst);
    EXPECT_EQ(p0.effective_abort, AbortPhase::kPreroll);
    ctrl.OnIterationEnd("abandoned", p0.in_retry_burst, /*abandon_retries=*/2);

    // Retry 1: 0 ms gap, abort suppressed, cleared when retry 1 recovers (ok).
    auto p1 = ctrl.PlanIteration(1, AbortPhase::kPreroll, 10, 1);
    EXPECT_TRUE(p1.in_retry_burst);
    EXPECT_TRUE(p1.skip_gap);
    EXPECT_EQ(p1.effective_abort, AbortPhase::kNone);
    EXPECT_EQ(p1.initial_stress_action, "retry_burst");
    ctrl.OnIterationEnd("ok", p1.in_retry_burst, /*abandon_retries=*/2);
    EXPECT_EQ(ctrl.retry_burst_remaining(), 0);

    // Iteration 2 resumes normal gap and normal abort schedule.
    auto p2 = ctrl.PlanIteration(2, AbortPhase::kPreroll, 10, 1);
    EXPECT_FALSE(p2.in_retry_burst);
    EXPECT_FALSE(p2.skip_gap);
    EXPECT_EQ(p2.effective_abort, AbortPhase::kPreroll);
  }
  {
    // Even if every retry in a 2-retry burst also abandons, the iteration
    // immediately following the final abandoned retry still gets a 0 ms gap.
    StressIterationController ctrl;
    auto p0 = ctrl.PlanIteration(0, AbortPhase::kNone, 0, 1);
    ctrl.OnIterationEnd("abandoned", p0.in_retry_burst, /*abandon_retries=*/2);
    auto p1 = ctrl.PlanIteration(1, AbortPhase::kNone, 0, 1);
    EXPECT_TRUE(p1.in_retry_burst);
    EXPECT_TRUE(p1.skip_gap);
    ctrl.OnIterationEnd("abandoned", p1.in_retry_burst, /*abandon_retries=*/2);
    auto p2 = ctrl.PlanIteration(2, AbortPhase::kNone, 0, 1);
    EXPECT_TRUE(p2.in_retry_burst);
    EXPECT_TRUE(p2.skip_gap);
    ctrl.OnIterationEnd("seek_abandoned", p2.in_retry_burst,
                        /*abandon_retries=*/2);
    auto p3 = ctrl.PlanIteration(3, AbortPhase::kNone, 0, 1);
    EXPECT_FALSE(p3.in_retry_burst);
    EXPECT_TRUE(p3.skip_gap);
  }

#if defined(__linux__) || defined(__ANDROID__)
  // F5: MemoryBallast::Maintain touches one word per page and sheds chunks when
  // MemAvailable falls below the 200 MiB floor.
  int64_t simulated_avail_kb = MemoryBallast::kMemAvailableFloorKb + 40 * 1024;
  MemoryBallast ballast(32, [&] { return simulated_avail_kb; });
  ASSERT_EQ(ballast.allocated_mb(), 32);
  ASSERT_EQ(ballast.chunk_count(), 2u);
  const uint64_t before_w0 = ballast.ReadPageWordForTest(0, 0);
  const uint64_t before_w1 = ballast.ReadPageWordForTest(0, 7);
  EXPECT_EQ(ballast.Maintain(simulated_avail_kb), 0);
  EXPECT_NE(ballast.ReadPageWordForTest(0, 0), before_w0);
  EXPECT_NE(ballast.ReadPageWordForTest(0, 7), before_w1);

  // First chunk shed brings simulated MemAvailable above floor (sheds 16 MiB):
  int call_idx = 0;
  MemoryBallast step_ballast(32, [&]() -> std::optional<int64_t> {
    if (call_idx < 2) {
      ++call_idx;
      return MemoryBallast::kMemAvailableFloorKb + 40 * 1024;
    }
    return MemoryBallast::kMemAvailableFloorKb + 6 * 1024;
  });
  ASSERT_EQ(step_ballast.allocated_mb(), 32);
  EXPECT_EQ(
      step_ballast.Maintain(MemoryBallast::kMemAvailableFloorKb - 10 * 1024),
      16);
  EXPECT_EQ(step_ballast.allocated_mb(), 16);

  // Sustained deficit sheds all remaining ballast chunks:
  simulated_avail_kb = MemoryBallast::kMemAvailableFloorKb - 25 * 1024;
  EXPECT_EQ(ballast.Maintain(simulated_avail_kb), 32);
  EXPECT_EQ(ballast.allocated_mb(), 0);
  EXPECT_EQ(ballast.chunk_count(), 0u);
#endif

  // In-player ABR video switching ladder, monotonic timestamp math, and
  // B-frame reorder boundary helpers.
  {
    VideoSwitchLadder ladder = BuildVideoSwitchLadder(
        "1080p.dmp", {"1080p.dmp", "480p.dmp", "720p.dmp"});
    ASSERT_EQ(ladder.clips.size(), 3u);
    EXPECT_EQ(ladder.start_index, 0u);
    EXPECT_EQ(ladder.clips[1], "480p.dmp");

    ladder = BuildVideoSwitchLadder("1080p.dmp",
                                    {"480p.dmp", "720p.dmp", "1080p.dmp"});
    ASSERT_EQ(ladder.clips.size(), 3u);
    EXPECT_EQ(ladder.start_index, 2u);
    EXPECT_EQ(ladder.clips[(ladder.start_index + 1) % ladder.clips.size()],
              "480p.dmp");

    ladder = BuildVideoSwitchLadder("1080p.dmp", {"480p.dmp", "720p.dmp"});
    ASSERT_EQ(ladder.clips.size(), 3u);
    EXPECT_EQ(ladder.start_index, 0u);
    EXPECT_EQ(ladder.clips[0], "1080p.dmp");
    EXPECT_EQ(ladder.clips[1], "480p.dmp");
  }
  {
    EXPECT_EQ(ComputeClipFrameDuration({Us(0), Us(42'000), Us(83'000)}, 24),
              Us(42'000));
    EXPECT_EQ(ComputeClipFrameDuration({Us(0), Us(33'333), Us(66'666)}, 30),
              Us(33'333));
    EXPECT_EQ(ComputeClipFrameDuration({Us(0)}, 24), Us(41'666));

    const MonotonicTimestampOffset next_start = ComputeMonotonicTimestampOffset(
        /*last_written_video_time=*/Us(5'000'000),
        /*prev_frame_duration=*/Us(42'000),
        /*next_clip_min_raw_ts=*/Us(0));
    EXPECT_EQ(next_start.next_start_pts, Us(5'042'000));
    EXPECT_EQ(next_start.offset, Us(5'042'000));

    // B-frame group: P(100ms), B(33ms), B(66ms), P(233ms).
    EXPECT_FALSE(IsCleanReorderBoundary(true, Us(33'333), false, Us(100'000)));
    EXPECT_FALSE(IsCleanReorderBoundary(true, Us(66'666), false, Us(100'000)));
    EXPECT_TRUE(IsCleanReorderBoundary(true, Us(233'333), false, Us(100'000)));
    EXPECT_TRUE(IsCleanReorderBoundary(true, Us(0), true, Us(100'000)));
    EXPECT_TRUE(IsCleanReorderBoundary(false, Us(0), false, Us(100'000)));

    EXPECT_EQ(ComputeSwitchPrerollRunway(Us(500'000)), Us(1'000'000));
    EXPECT_EQ(ComputeSwitchPrerollRunway(Us(1'500'000)), Us(1'500'000));
    EXPECT_EQ(ComputeSwitchPrerollRunway(Us(5'000'000)), Us(2'000'000));

    // Carry remaining switch interval across audio-loop Seek(0):
    // 5 s audio loop with 12 s interval -> 7 s remaining after loop 0, 2 s
    // remaining after loop 1, so the switch triggers during loop 2.
    const std::chrono::microseconds after_loop0 =
        ComputeNextSwitchMediaTimeAfterLoop(Us(12'000'000), Us(5'000'000),
                                            Us(12'000'000), Us(0));
    EXPECT_EQ(after_loop0, Us(7'000'000));
    const std::chrono::microseconds after_loop1 =
        ComputeNextSwitchMediaTimeAfterLoop(after_loop0, Us(5'000'000),
                                            Us(12'000'000), Us(0));
    EXPECT_EQ(after_loop1, Us(2'000'000));
    // Clamped to [0, switch_every] and anchored at new_loop_start_time.
    EXPECT_EQ(ComputeNextSwitchMediaTimeAfterLoop(Us(15'042'000), Us(5'000'000),
                                                  Us(10'000'000), Us(100'000)),
              Us(10'100'000));
    EXPECT_EQ(ComputeNextSwitchMediaTimeAfterLoop(Us(4'000'000), Us(5'000'000),
                                                  Us(10'000'000), Us(50'000)),
              Us(50'000));
  }

  // Concurrent two-decoder helpers: schedule classification, alternating output
  // modes, holder recreation cadence, error attribution, and status resolution.
  {
    const OverlapSchedule pos = ClassifyOverlapSchedule(250);
    EXPECT_FALSE(pos.concurrent_destroy);
    EXPECT_EQ(pos.pre_create_delay_ms, 0);
    EXPECT_EQ(pos.post_present_hold_ms, 250);

    const OverlapSchedule zero = ClassifyOverlapSchedule(0);
    EXPECT_FALSE(zero.concurrent_destroy);
    EXPECT_EQ(zero.pre_create_delay_ms, 0);
    EXPECT_EQ(zero.post_present_hold_ms, 0);

    const OverlapSchedule race = ClassifyOverlapSchedule(-1);
    EXPECT_TRUE(race.concurrent_destroy);
    EXPECT_EQ(race.pre_create_delay_ms, 0);
    EXPECT_EQ(race.post_present_hold_ms, 0);

    const OverlapSchedule stagger = ClassifyOverlapSchedule(-25);
    EXPECT_TRUE(stagger.concurrent_destroy);
    EXPECT_EQ(stagger.pre_create_delay_ms, 25);
    EXPECT_EQ(stagger.post_present_hold_ms, 0);

    // Overlap mode alternates punch_out (false) and decode_to_texture (true).
    EXPECT_FALSE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kOverlap,
                                                      false, 0));
    EXPECT_TRUE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kOverlap,
                                                     false, 1));
    EXPECT_FALSE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kOverlap,
                                                      false, 2));
    EXPECT_TRUE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kOverlap,
                                                     true, 0));
    EXPECT_FALSE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kOverlap,
                                                      true, 1));
    // Non-overlap modes always keep the configured base mode.
    EXPECT_FALSE(ShouldUseDecodeToTextureForIteration(ConcurrentMode::kHolder,
                                                      false, 1));
    EXPECT_FALSE(
        ShouldUseDecodeToTextureForIteration(ConcurrentMode::kNone, false, 1));

    // Holder recreation skips iteration 0 and fires on multiples of N.
    EXPECT_FALSE(ShouldRecreateHolder(0, 0));
    EXPECT_FALSE(ShouldRecreateHolder(0, 5));
    EXPECT_FALSE(ShouldRecreateHolder(5, 0));
    EXPECT_FALSE(ShouldRecreateHolder(5, 4));
    EXPECT_TRUE(ShouldRecreateHolder(5, 5));
    EXPECT_TRUE(ShouldRecreateHolder(5, 10));

    // Default-off mode preserves main error verbatim without prefix.
    const MergedConcurrentError off_err = MergeConcurrentPlayerErrors(
        /*concurrent_active=*/false,
        ConcurrentErrorInput{"main", 1, "start failed"}, std::nullopt);
    EXPECT_TRUE(off_err.has_error);
    EXPECT_EQ(off_err.error_code, 1);
    EXPECT_EQ(off_err.message, "start failed");

    // Concurrent mode prefixes player id and preserves both errors.
    const MergedConcurrentError both_err = MergeConcurrentPlayerErrors(
        /*concurrent_active=*/true,
        ConcurrentErrorInput{"main", 1, "OMX 0x80001000"},
        ConcurrentErrorInput{"holder", 2, "OMX 0x80001013"});
    EXPECT_TRUE(both_err.has_error);
    EXPECT_EQ(both_err.error_code, 1);
    EXPECT_EQ(both_err.message,
              "[main] OMX 0x80001000; [holder] OMX 0x80001013");

    const MergedConcurrentError sec_only = MergeConcurrentPlayerErrors(
        /*concurrent_active=*/true, std::nullopt,
        ConcurrentErrorInput{"prev_overlap", 1, "NO_MEMORY"});
    EXPECT_TRUE(sec_only.has_error);
    EXPECT_EQ(sec_only.error_code, 1);
    EXPECT_EQ(sec_only.message, "[prev_overlap] NO_MEMORY");

    // Secondary errors other than a lost surface always fail the iteration
    // (never masked by ok or expected stress statuses).
    EXPECT_EQ(
        ResolveConcurrentIterationStatus("ok", false, true, true,
                                         ConcurrentMode::kHolder, std::nullopt),
        "holder_error");
    EXPECT_EQ(ResolveConcurrentIterationStatus("aborted_preroll", false, true,
                                               true, ConcurrentMode::kOverlap,
                                               std::nullopt),
              "overlap_error");
    EXPECT_EQ(
        ResolveConcurrentIterationStatus("create_failed", true, false, true,
                                         ConcurrentMode::kHolder, std::nullopt),
        "create_failed");
    EXPECT_FALSE(IsExpectedStressStatus("holder_error"));
    EXPECT_FALSE(IsExpectedStressStatus("overlap_error"));

    // F2 regression: AppendSecondaryError accumulates multiple drained
    // secondary errors on one iteration without dropping later ones.
    std::optional<ConcurrentErrorInput> drained;
    AppendSecondaryError(&drained, ConcurrentErrorInput{"holder", std::nullopt,
                                                        "teardown failed"});
    AppendSecondaryError(&drained,
                         ConcurrentErrorInput{"holder", 1, "restart failed"});
    ASSERT_TRUE(drained.has_value());
    EXPECT_EQ(drained->error_code, 1);
    EXPECT_EQ(drained->message, "teardown failed; restart failed");
  }

  // Silent video decoder freeze detection: ratio parsing, presented/due
  // progress evaluation, first_frame_only, and playback_video_stalled status.
  {
    double parsed = -1.0;
    EXPECT_TRUE(ParseBoundedDouble("0", 0.0, 1.0, &parsed));
    EXPECT_DOUBLE_EQ(parsed, 0.0);
    EXPECT_TRUE(ParseBoundedDouble("0.5", 0.0, 1.0, &parsed));
    EXPECT_DOUBLE_EQ(parsed, 0.5);
    EXPECT_TRUE(ParseBoundedDouble("1.0", 0.0, 1.0, &parsed));
    EXPECT_DOUBLE_EQ(parsed, 1.0);
    EXPECT_FALSE(ParseBoundedDouble("", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("-0.1", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("1.01", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("nan", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("inf", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("0.5abc", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble(" 0.5", 0.0, 1.0, &parsed));
    EXPECT_FALSE(ParseBoundedDouble("0x1p-1", 0.0, 1.0, &parsed));

    // Sony OMX regression: fast decoder swallows 41 of 72 frames during
    // preroll on a 3 s clip (due=71), then consumes the remaining 31 during
    // Play() with 0 drops -> healthy (71/71 = 1.0, not stalled).
    const VideoPlaybackProgress sony_fast = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{71, 72, 41, 31}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.5);
    EXPECT_EQ(sony_fast.frames_due, 71);
    EXPECT_EQ(sony_fast.frames_written, 72);
    EXPECT_EQ(sony_fast.frames_consumed, 72);
    EXPECT_EQ(sony_fast.frames_consumed_preroll, 41);
    EXPECT_EQ(sony_fast.frames_consumed_play, 31);
    EXPECT_EQ(sony_fast.frames_presented, 71);
    EXPECT_DOUBLE_EQ(sony_fast.presented_ratio, 1.0);
    EXPECT_FALSE(sony_fast.first_frame_only);
    EXPECT_FALSE(sony_fast.stalled);

    // Multi-loop short clip (2 passes of 3 s VP9): healthy 142/142.
    const VideoPlaybackProgress multi_loop = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{71, 72, 41, 31},
         VideoPlaybackPassStats{71, 72, 38, 34}},
        /*frames_dropped=*/0, /*min_presented_ratio=*/0.5);
    EXPECT_EQ(multi_loop.frames_due, 142);
    EXPECT_EQ(multi_loop.frames_presented, 142);
    EXPECT_FALSE(multi_loop.first_frame_only);
    EXPECT_FALSE(multi_loop.stalled);

    // Frozen decoder after 1 preroll frame (TCL case: due=120, written=240,
    // preroll=1, play=0) with flag off: first_frame_only=true, stalled=false.
    const VideoPlaybackProgress frozen_off = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{120, 240, 1, 0}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.0);
    EXPECT_EQ(frozen_off.frames_due, 120);
    EXPECT_EQ(frozen_off.frames_presented, 1);
    EXPECT_TRUE(frozen_off.first_frame_only);
    EXPECT_FALSE(frozen_off.stalled);

    // Same freeze with flag on (0.5): stalled=true with raw counts in message.
    const VideoPlaybackProgress frozen_on = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{120, 240, 1, 0}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.5);
    EXPECT_TRUE(frozen_on.first_frame_only);
    EXPECT_TRUE(frozen_on.stalled);
    const std::string msg = FormatVideoStallMessage(frozen_on, 0.5);
    EXPECT_NE(msg.find("presented=1 due=120 written=240 consumed=1 "
                       "(preroll=1 play=0) dropped=0"),
              std::string::npos);
    EXPECT_NE(msg.find("first_frame_only=1"), std::string::npos);

    // Decoder that stops after N=20 frames (preroll=12, play=8) on 5 s play.
    const VideoPlaybackProgress stops_at_n = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{120, 240, 12, 8}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.5);
    EXPECT_EQ(stops_at_n.frames_presented, 20);
    EXPECT_FALSE(stops_at_n.first_frame_only);
    EXPECT_TRUE(stops_at_n.stalled);

    // Excess buffering in pass 0 (155 consumed for 120 due) cannot mask a
    // frozen pass 1 (8 consumed for 120 due) or 100% dropped frames.
    const VideoPlaybackProgress loop1_freeze = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{120, 240, 35, 120},
         VideoPlaybackPassStats{120, 240, 8, 0}},
        /*frames_dropped=*/0, /*min_presented_ratio=*/0.6);
    EXPECT_EQ(loop1_freeze.frames_presented, 128);
    EXPECT_TRUE(loop1_freeze.stalled);

    const VideoPlaybackProgress all_dropped = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{120, 240, 35, 120}}, /*frames_dropped=*/120,
        /*min_presented_ratio=*/0.5);
    EXPECT_EQ(all_dropped.frames_presented, 0);
    EXPECT_TRUE(all_dropped.first_frame_only);
    EXPECT_TRUE(all_dropped.stalled);

    // Ultra-short clip completely consumed in preroll (36/36) is healthy.
    const VideoPlaybackProgress ultra_short = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{35, 36, 36, 0}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.5);
    EXPECT_EQ(ultra_short.frames_presented, 35);
    EXPECT_FALSE(ultra_short.first_frame_only);
    EXPECT_FALSE(ultra_short.stalled);

    const VideoPlaybackProgress zero_due = EvaluateVideoPlaybackPasses(
        {VideoPlaybackPassStats{0, 0, 0, 0}}, /*frames_dropped=*/0,
        /*min_presented_ratio=*/0.5);
    EXPECT_FALSE(zero_due.first_frame_only);
    EXPECT_FALSE(zero_due.stalled);

    // playback_video_stalled is a real failure, not an expected stress status.
    EXPECT_FALSE(IsExpectedStressStatus("playback_video_stalled"));
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "playback_video_stalled", false, true, false,
                  ConcurrentMode::kNone, std::nullopt),
              "playback_video_stalled");
  }

  // Start trigger parsing, cadence gating, surface-return state machine, and
  // surface_lost expected status classification.
  {
    StartTriggerSpec spec;
    std::string err;
    EXPECT_TRUE(ParseStartTrigger("none", &spec, &err));
    EXPECT_EQ(spec.mode, StartTriggerMode::kNone);
    EXPECT_TRUE(ParseStartTrigger("surface", &spec, &err));
    EXPECT_EQ(spec.mode, StartTriggerMode::kSurface);
    EXPECT_TRUE(
        ParseStartTrigger("file:/sdcard/Download/go.flag", &spec, &err));
    EXPECT_EQ(spec.mode, StartTriggerMode::kFile);
    EXPECT_EQ(spec.file_path, "/sdcard/Download/go.flag");
    EXPECT_FALSE(ParseStartTrigger("file:relative.flag", &spec, &err));
    EXPECT_FALSE(ParseStartTrigger("file:", &spec, &err));
    EXPECT_FALSE(ParseStartTrigger("file:/tmp/has space", &spec, &err));
    EXPECT_FALSE(ParseStartTrigger("unknown", &spec, &err));

    // trigger_every=0 -> iteration 0 only; N>=1 -> multiples of N.
    EXPECT_FALSE(ShouldArmStartTrigger(StartTriggerMode::kNone, 0, 0));
    EXPECT_FALSE(ShouldArmStartTrigger(StartTriggerMode::kNone, 1, 0));
    EXPECT_TRUE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 0, 0));
    EXPECT_FALSE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 0, 1));
    EXPECT_TRUE(ShouldArmStartTrigger(StartTriggerMode::kFile, 1, 0));
    EXPECT_TRUE(ShouldArmStartTrigger(StartTriggerMode::kFile, 1, 1));
    EXPECT_TRUE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 3, 0));
    EXPECT_FALSE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 3, 1));
    EXPECT_FALSE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 3, 2));
    EXPECT_TRUE(ShouldArmStartTrigger(StartTriggerMode::kSurface, 3, 3));

    // SurfaceReturnTriggerTracker: must see loss before firing on available.
    {
      SurfaceReturnTriggerTracker tracker;
      bool just_lost = false;
      EXPECT_FALSE(tracker.Update(true, &just_lost));
      EXPECT_FALSE(just_lost);
      EXPECT_FALSE(tracker.saw_lost());
      EXPECT_FALSE(tracker.Update(false, &just_lost));
      EXPECT_TRUE(just_lost);
      EXPECT_TRUE(tracker.saw_lost());
      EXPECT_FALSE(tracker.Update(false, &just_lost));
      EXPECT_FALSE(just_lost);
      EXPECT_TRUE(tracker.Update(true, &just_lost));
      EXPECT_FALSE(just_lost);
    }
    // Already backgrounded when armed -> fires immediately on first return.
    {
      SurfaceReturnTriggerTracker tracker;
      bool just_lost = false;
      EXPECT_FALSE(tracker.Update(false, &just_lost));
      EXPECT_TRUE(just_lost);
      EXPECT_TRUE(tracker.Update(true, &just_lost));
    }

    // SurfaceReturnTriggerLatch: state decode + cross-iteration latch so a
    // surfaceCreated arriving before the next iteration arms is never missed.
    {
      const SurfaceTriggerState decoded = DecodeSurfaceTriggerState(
          /*live=*/1, /*ever_lost=*/1, /*return_generation=*/5);
      EXPECT_EQ(decoded.return_generation, 5);
      EXPECT_TRUE(decoded.surface_live);
      EXPECT_TRUE(decoded.ever_lost);

      SurfaceReturnTriggerLatch latch;
      bool just_lost = false;

      // Iter 0: initial launch (return_gen=0, live=true) must NOT fire, even
      // if armed before initial surfaceCreated (live=false -> live=true with
      // ever_lost=false, return_gen=0).
      latch.BeginWait();
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(0, 0, 0), false, &just_lost));
      EXPECT_TRUE(just_lost);
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(1, 0, 0), true, &just_lost));
      EXPECT_FALSE(just_lost);
      // Background -> foreground increments return_gen to 1 -> fires.
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(0, 1, 0), false, &just_lost));
      EXPECT_TRUE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 1), true, &just_lost));
      EXPECT_FALSE(latch.latched_on_first_poll());
      EXPECT_EQ(latch.consumed_generation(), 1);

      // Iter 1 race: while iter 0 was tearing down, surfaceDestroyed then
      // surfaceCreated already happened (return_gen=2, live=true, avail=true).
      // Arming iter 1 latches return_gen=2 and fires on the first poll.
      latch.BeginWait();
      EXPECT_TRUE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 2), true, &just_lost));
      EXPECT_FALSE(just_lost);
      EXPECT_TRUE(latch.latched_on_first_poll());
      EXPECT_EQ(latch.consumed_generation(), 2);

      // Iter 2: no new return since gen=2 -> must NOT fire again on gen=2.
      latch.BeginWait();
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 2), true, &just_lost));
      // Reverse-callback window on surfaceDestroyed (Java live=false before
      // native available flips false) must NOT fire even if return_gen > 2.
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(0, 1, 3), true, &just_lost));
      EXPECT_TRUE(just_lost);
      // Backgrounded again with unconsumed gen=3 must wait until live=true.
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(0, 1, 3), false, &just_lost));
      EXPECT_TRUE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 4), true, &just_lost));
      EXPECT_FALSE(latch.latched_on_first_poll());
      EXPECT_EQ(latch.consumed_generation(), 4);

      // --trigger-every N > 1: SyncGeneration at the start of an unarmed
      // iteration consumes a stale return from an earlier unarmed iteration
      // (gen=5) so the next armed iteration does not falsely latch it, while a
      // return arriving during iteration N-1 teardown (gen=6) still latches.
      latch.SyncGeneration(5);
      EXPECT_EQ(latch.consumed_generation(), 5);
      latch.BeginWait();
      EXPECT_FALSE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 5), true, &just_lost));
      EXPECT_TRUE(
          latch.Poll(DecodeSurfaceTriggerState(1, 1, 6), true, &just_lost));
      EXPECT_EQ(latch.consumed_generation(), 6);
    }

    // surface_lost classification & expected stress status.
    EXPECT_TRUE(IsExpectedStressStatus("surface_lost"));
    EXPECT_FALSE(IsExpectedStressStatus("trigger_timeout"));
    EXPECT_TRUE(
        IsSurfaceLostErrorMessage("Video surface is not available now"));
    EXPECT_TRUE(IsSurfaceLostErrorMessage(
        "Failed to initialize video decoder with error: "
        "Video surface does not exist."));
    EXPECT_TRUE(IsSurfaceLostErrorMessage(
        "Failed to initialize the ExoPlayer: Could not acquire video surface "
        "for ExoPlayer"));
    EXPECT_TRUE(IsSurfaceLostErrorMessage(
        "ExoPlayer surface is destroyed before playback ended"));
    EXPECT_TRUE(IsSurfaceLostErrorMessage(
        "Failed to initialize the ExoPlayer: Could not create Java "
        "ExoPlayerBridge"));
    EXPECT_FALSE(IsSurfaceLostErrorMessage(
        "Failed to initialize video decoder with error: start failed"));
    EXPECT_FALSE(IsSurfaceLostErrorMessage(
        "ExoPlayer playback error MediaCodecVideoRenderer error"));
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "create_failed", true, false, false, ConcurrentMode::kNone,
                  std::nullopt, /*main_error_is_surface_lost=*/true),
              "surface_lost");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "initialize_failed", true, false, false,
                  ConcurrentMode::kNone, std::nullopt,
                  /*main_error_is_surface_lost=*/true),
              "surface_lost");
    // Secondary codec error or watchdog hang still overrides surface_lost.
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "create_failed", true, false, true, ConcurrentMode::kHolder,
                  std::nullopt, /*main_error_is_surface_lost=*/true),
              "holder_error");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "create_failed", true, false, false, ConcurrentMode::kNone,
                  "destroy", /*main_error_is_surface_lost=*/true),
              "destroy_hung");
    // A previous overlap player that only lost the surface gives surface_lost
    // and not overlap_error, whether or not the main player lost it too.
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "ok", false, true, true, ConcurrentMode::kOverlap,
                  std::nullopt, /*main_error_is_surface_lost=*/false,
                  /*secondary_error_is_surface_lost=*/true),
              "surface_lost");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "create_failed", true, false, true, ConcurrentMode::kOverlap,
                  std::nullopt, /*main_error_is_surface_lost=*/true,
                  /*secondary_error_is_surface_lost=*/true),
              "surface_lost");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "aborted_preroll", false, true, true,
                  ConcurrentMode::kOverlap, std::nullopt,
                  /*main_error_is_surface_lost=*/false,
                  /*secondary_error_is_surface_lost=*/true),
              "surface_lost");
    // Any other error of that player is still overlap_error, a failure of the
    // main player keeps its own status, and a hang overrides both.
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "ok", false, true, true, ConcurrentMode::kOverlap,
                  std::nullopt, /*main_error_is_surface_lost=*/false,
                  /*secondary_error_is_surface_lost=*/false),
              "overlap_error");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "create_failed", true, false, true, ConcurrentMode::kOverlap,
                  std::nullopt, /*main_error_is_surface_lost=*/false,
                  /*secondary_error_is_surface_lost=*/true),
              "create_failed");
    EXPECT_EQ(ResolveConcurrentIterationStatus(
                  "ok", false, true, true, ConcurrentMode::kOverlap,
                  "overlap_destroy", /*main_error_is_surface_lost=*/false,
                  /*secondary_error_is_surface_lost=*/true),
              "overlap_destroy_hung");
  }
}

}  // namespace
}  // namespace starboard
