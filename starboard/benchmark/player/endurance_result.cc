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

#include "starboard/benchmark/player/endurance_result.h"

#include <time.h>

#include <cerrno>
#include <cstring>
#include <ctime>

#include "starboard/common/log.h"

namespace starboard {
namespace {

using Duration = IterationResult::Duration;
using WallTime = IterationResult::WallTime;

int64_t ToEpochMilliseconds(WallTime time) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             time.time_since_epoch())
      .count();
}

// Local time as "YYYY-MM-DD HH:MM:SS.mmm".
std::string FormatLocalTime(WallTime time) {
  const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
  std::tm local_time = {};
  localtime_r(&seconds, &local_time);
  char date_time[32];
  std::strftime(date_time, sizeof(date_time), "%Y-%m-%d %H:%M:%S", &local_time);
  char result[40];
  std::snprintf(result, sizeof(result), "%s.%03d", date_time,
                static_cast<int>(ToEpochMilliseconds(time) % 1000));
  return result;
}

// Milliseconds with three decimals, or nothing if |duration| is not set.
std::string FormatMilliseconds(std::optional<Duration> duration) {
  if (!duration) {
    return "";
  }
  char result[32];
  std::snprintf(result, sizeof(result), "%.3f",
                std::chrono::duration<double, std::milli>(*duration).count());
  return result;
}

template <typename T>
std::string FormatInteger(std::optional<T> value) {
  return value ? std::to_string(*value) : "";
}

// Puts |field| in double quotes, so that it can hold commas. A quote inside
// is doubled, and a line end becomes a space, so that a row stays one line.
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

struct CsvColumn {
  const char* name;
  std::string (*format)(const IterationResult& result);
};

// The columns, in the order of the file.
constexpr CsvColumn kCsvColumns[] = {
    {"iteration",
     [](const IterationResult& result) {
       return std::to_string(result.iteration);
     }},
    {"start_time",
     [](const IterationResult& result) {
       return FormatLocalTime(result.start_time);
     }},
    {"start_epoch_ms",
     [](const IterationResult& result) {
       return std::to_string(ToEpochMilliseconds(result.start_time));
     }},
    {"video", [](const IterationResult& result) { return result.video; }},
    {"gap_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.gap);
     }},
    {"create_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.create);
     }},
    {"create_to_initialized_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.create_to_initialized);
     }},
    {"create_to_presenting_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.create_to_presenting);
     }},
    {"destroy_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.destroy);
     }},
    {"status", [](const IterationResult& result) { return result.status; }},
    {"error_code",
     [](const IterationResult& result) {
       return FormatInteger(result.error_code);
     }},
    {"error_message",
     [](const IterationResult& result) {
       return result.error_code ? QuoteCsvField(result.error_message)
                                : std::string();
     }},
    {"startup_wall_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.startup_wall);
     }},
    {"startup_cpu_ms",
     [](const IterationResult& result) {
       return FormatMilliseconds(result.startup_cpu);
     }},
    {"rss_kb",
     [](const IterationResult& result) {
       return FormatInteger(result.rss_kb);
     }},
    {"rss_peak_kb",
     [](const IterationResult& result) {
       return FormatInteger(result.rss_peak_kb);
     }},
    {"end_epoch_ms",
     [](const IterationResult& result) {
       return result.end_time
                  ? std::to_string(ToEpochMilliseconds(*result.end_time))
                  : std::string();
     }},
};

}  // namespace

std::string ResolveIterationStatus(std::string_view step_status,
                                   bool has_player_error,
                                   std::optional<std::string_view> hung_step) {
  if (hung_step) {
    return std::string(*hung_step) + kStatusHungSuffix;
  }
  if (has_player_error && step_status == kStatusOk) {
    return kStatusError;
  }
  return std::string(step_status);
}

std::string FormatCsvHeader() {
  std::string header;
  for (const CsvColumn& column : kCsvColumns) {
    if (!header.empty()) {
      header += ',';
    }
    header += column.name;
  }
  return header;
}

std::string FormatCsvRow(const IterationResult& result) {
  std::string row;
  bool first = true;
  for (const CsvColumn& column : kCsvColumns) {
    if (!first) {
      row += ',';
    }
    first = false;
    row += column.format(result);
  }
  return row;
}

CsvWriter::CsvWriter(const std::string& path)
    : file_(std::fopen(path.c_str(), "w")) {
  if (!file_) {
    SB_LOG(ERROR) << "Cannot open " << path << ": " << std::strerror(errno);
  }
}

void CsvWriter::WriteLine(std::string_view line) {
  std::lock_guard<std::mutex> lock(mutex_);
  const bool written =
      file_ &&
      std::fwrite(line.data(), 1, line.size(), file_.get()) == line.size() &&
      std::fputc('\n', file_.get()) != EOF && std::fflush(file_.get()) == 0;
  if (!written && !write_failed_) {
    write_failed_ = true;
    SB_LOG(ERROR) << "Cannot write the results: "
                  << (file_ ? std::strerror(errno) : "the file is not open");
  }
}

bool CsvWriter::write_failed() {
  std::lock_guard<std::mutex> lock(mutex_);
  return write_failed_;
}

}  // namespace starboard
