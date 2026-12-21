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

#include "third_party/starboard/rdk/shared/memory_pressure_utils.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <unordered_set>

namespace starboard {
namespace rdk {
namespace {

constexpr int64_t kMicrosecondsPerSecond = 1000000;
constexpr int64_t kNormalCheckIntervalUs = 1 * kMicrosecondsPerSecond;
constexpr int64_t kPressureCheckIntervalUs = 2 * kMicrosecondsPerSecond;
constexpr int64_t kDefaultCpuMemoryPressureMb = 500;
constexpr int64_t kBytesPerMb = 1024 * 1024;
constexpr int64_t kInitialBackoffSeconds = 5;
constexpr int64_t kMaxBackoffSeconds = 60;
constexpr int64_t kGrowthResetBytes = 8 * 1024 * 1024;

bool IsAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

std::string_view TrimWhitespace(std::string_view text) {
  while (!text.empty() && IsAsciiSpace(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && IsAsciiSpace(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

bool ControllersContainMemory(std::string_view controllers) {
  while (!controllers.empty()) {
    const size_t comma = controllers.find(',');
    const std::string_view token =
        comma == std::string_view::npos ? controllers : controllers.substr(0, comma);
    if (token == "memory") {
      return true;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    controllers.remove_prefix(comma + 1);
  }
  return false;
}

bool ParseStrictNonNegativeInt64(std::string_view text,
                                 int64_t* value,
                                 bool clamp_overflow) {
  text = TrimWhitespace(text);
  if (text.empty()) {
    return false;
  }
  for (char c : text) {
    if (!IsAsciiDigit(c)) {
      return false;
    }
  }

  int64_t result = 0;
  constexpr int64_t kMaxInt64 = std::numeric_limits<int64_t>::max();
  for (char c : text) {
    const int digit = c - '0';
    if (result > (kMaxInt64 - digit) / 10) {
      if (!clamp_overflow) {
        return false;
      }
      *value = kMaxInt64;
      return true;
    }
    result = result * 10 + digit;
  }
  *value = result;
  return true;
}

bool ReadFileToString(const char* path, std::string* out) {
  if (!path || !out) {
    return false;
  }
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }

  out->clear();
  char buffer[4096];
  constexpr size_t kMaxBytes = 64 * 1024;
  while (out->size() < kMaxBytes) {
    const ssize_t n = read(fd, buffer, sizeof(buffer));
    if (n > 0) {
      out->append(buffer, static_cast<size_t>(n));
    } else if (n == 0) {
      close(fd);
      return true;
    } else if (errno != EINTR) {
      close(fd);
      return false;
    }
  }
  close(fd);
  return true;
}

std::optional<int64_t> ReadCgroupLimitForInfo(std::string_view cgroup_root,
                                              const CgroupInfo& info) {
  const char* limit_file =
      info.version == CgroupVersion::kV1 ? "memory.limit_in_bytes"
      : info.version == CgroupVersion::kV2 ? "memory.max"
                                           : nullptr;
  if (!limit_file) {
    return std::nullopt;
  }
  const std::string path = BuildCgroupFilePath(cgroup_root, info, limit_file);
  if (path.empty()) {
    return std::nullopt;
  }
  std::string contents;
  if (!ReadFileToString(path.c_str(), &contents)) {
    return std::nullopt;
  }
  return ParseCgroupLimitBytes(contents);
}

int64_t ScalePercentage(int64_t value, int64_t percent) {
  if (value <= 0 || percent <= 0) {
    return 0;
  }
  if (value <= std::numeric_limits<int64_t>::max() / percent) {
    return (value * percent) / 100;
  }
  return (value / 100) * percent;
}

}  // namespace

CgroupInfo ParseProcCgroup(std::string_view contents) {
  CgroupInfo v2_fallback;
  bool has_v2 = false;

  while (!contents.empty()) {
    const size_t newline = contents.find('\n');
    std::string_view line =
        newline == std::string_view::npos ? contents : contents.substr(0, newline);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    const size_t first_colon = line.find(':');
    if (first_colon != std::string_view::npos) {
      const size_t second_colon = line.find(':', first_colon + 1);
      if (second_colon != std::string_view::npos) {
        const std::string_view id = line.substr(0, first_colon);
        const std::string_view controllers =
            line.substr(first_colon + 1, second_colon - first_colon - 1);
        const std::string_view path = line.substr(second_colon + 1);

        if (ControllersContainMemory(controllers)) {
          return {CgroupVersion::kV1, std::string(path)};
        }
        if (id == "0" && controllers.empty() && !has_v2) {
          v2_fallback = {CgroupVersion::kV2, std::string(path)};
          has_v2 = true;
        }
      }
    }

    if (newline == std::string_view::npos) {
      break;
    }
    contents.remove_prefix(newline + 1);
  }

  return has_v2 ? v2_fallback : CgroupInfo{};
}

std::string BuildCgroupFilePath(std::string_view cgroup_root,
                                const CgroupInfo& info,
                                std::string_view file_name) {
  if (info.version == CgroupVersion::kNone || info.path.empty() ||
      info.path.front() != '/' || cgroup_root.empty() || file_name.empty()) {
    return std::string();
  }
  while (cgroup_root.size() > 1 && cgroup_root.back() == '/') {
    cgroup_root.remove_suffix(1);
  }

  std::string result(cgroup_root);
  if (info.version == CgroupVersion::kV1) {
    result.append("/memory");
  }
  if (info.path != "/") {
    result.append(info.path);
  }
  if (result.back() != '/') {
    result.push_back('/');
  }
  result.append(file_name);
  return result;
}

std::optional<int64_t> ParseCgroupLimitBytes(std::string_view text) {
  text = TrimWhitespace(text);
  if (text.empty() || text == "max") {
    return std::nullopt;
  }
  int64_t value = 0;
  if (!ParseStrictNonNegativeInt64(text, &value, /*clamp_overflow=*/true) ||
      value <= 0) {
    return std::nullopt;
  }
  return value;
}

bool IsBoundedCgroupLimit(std::optional<int64_t> limit_bytes,
                          int64_t physical_ram_bytes) {
  if (!limit_bytes.has_value() || *limit_bytes <= 0) {
    return false;
  }
  if (physical_ram_bytes > 0 && *limit_bytes >= physical_ram_bytes) {
    return false;
  }
  return true;
}

int CountCgroupProcs(std::string_view contents) {
  std::unordered_set<int64_t> pids;
  while (!contents.empty()) {
    const size_t newline = contents.find('\n');
    const std::string_view line =
        newline == std::string_view::npos ? contents : contents.substr(0, newline);
    int64_t pid = 0;
    if (ParseStrictNonNegativeInt64(line, &pid, /*clamp_overflow=*/false) &&
        pid > 0) {
      pids.insert(pid);
    }
    if (newline == std::string_view::npos) {
      break;
    }
    contents.remove_prefix(newline + 1);
  }
  return static_cast<int>(pids.size());
}

bool IsIsolatedCgroup(const CgroupInfo& info,
                      std::optional<int64_t> limit_bytes,
                      int64_t physical_ram_bytes,
                      int proc_count) {
  if (info.version == CgroupVersion::kNone || info.path.empty() ||
      info.path == "/") {
    return false;
  }
  if (IsBoundedCgroupLimit(limit_bytes, physical_ram_bytes)) {
    return true;
  }
  return proc_count <= 1;
}

MemoryStatValues ParseMemoryStat(std::string_view contents) {
  MemoryStatValues values;
  while (!contents.empty()) {
    const size_t newline = contents.find('\n');
    std::string_view line =
        newline == std::string_view::npos ? contents : contents.substr(0, newline);
    line = TrimWhitespace(line);
    if (!line.empty()) {
      const size_t sep = line.find_first_of(" \t");
      if (sep != std::string_view::npos) {
        const std::string_view key = line.substr(0, sep);
        const std::string_view val_str = line.substr(sep + 1);
        if (key == "total_inactive_file") {
          int64_t val = 0;
          if (ParseStrictNonNegativeInt64(val_str, &val,
                                          /*clamp_overflow=*/false)) {
            values.total_inactive_file_bytes = val;
          }
        } else if (key == "inactive_file") {
          int64_t val = 0;
          if (ParseStrictNonNegativeInt64(val_str, &val,
                                          /*clamp_overflow=*/false)) {
            values.inactive_file_bytes = val;
          }
        }
      }
    }
    if (newline == std::string_view::npos) {
      break;
    }
    contents.remove_prefix(newline + 1);
  }
  return values;
}

int64_t ComputeWorkingSetBytes(int64_t usage_bytes,
                               int64_t inactive_file_bytes) {
  if (usage_bytes <= 0) {
    return 0;
  }
  const int64_t reclaimable = std::max<int64_t>(0, inactive_file_bytes);
  return std::max<int64_t>(0, usage_bytes - reclaimable);
}

int64_t ParseProcStatusUsedMemoryBytes(std::string_view contents) {
  bool found_rss = false;
  int64_t vm_rss_kb = 0;
  int64_t vm_swap_kb = 0;

  while (!contents.empty()) {
    const size_t newline = contents.find('\n');
    std::string_view line =
        newline == std::string_view::npos ? contents : contents.substr(0, newline);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    auto parse_kb_field = [](std::string_view l, std::string_view key,
                             int64_t* out_kb) -> bool {
      if (l.size() < key.size() || l.substr(0, key.size()) != key) {
        return false;
      }
      std::string_view rest = TrimWhitespace(l.substr(key.size()));
      const size_t digits_end = rest.find_first_not_of("0123456789");
      if (digits_end != std::string_view::npos) {
        rest = rest.substr(0, digits_end);
      }
      return ParseStrictNonNegativeInt64(rest, out_kb,
                                         /*clamp_overflow=*/false);
    };

    if (parse_kb_field(line, "VmRSS:", &vm_rss_kb)) {
      found_rss = true;
    } else {
      parse_kb_field(line, "VmSwap:", &vm_swap_kb);
    }

    if (newline == std::string_view::npos) {
      break;
    }
    contents.remove_prefix(newline + 1);
  }

  if (!found_rss) {
    return 0;
  }
  return (vm_rss_kb + vm_swap_kb) * 1024;
}

int64_t ReadTotalCPUMemoryFromPaths(const char* proc_cgroup_path,
                                    const char* cgroup_root,
                                    int64_t physical_ram_bytes) {
  int64_t limit_in_bytes = std::numeric_limits<int64_t>::max();
  std::string cgroup_contents;
  if (cgroup_root && ReadFileToString(proc_cgroup_path, &cgroup_contents)) {
    const CgroupInfo info = ParseProcCgroup(cgroup_contents);
    const std::optional<int64_t> limit =
        ReadCgroupLimitForInfo(cgroup_root, info);
    if (limit.has_value() && *limit > 0) {
      limit_in_bytes = *limit;
    }
  }

  if (physical_ram_bytes <= 0) {
    return limit_in_bytes == std::numeric_limits<int64_t>::max()
               ? 0
               : limit_in_bytes;
  }
  return std::min(limit_in_bytes, physical_ram_bytes);
}

int64_t ReadUsedCPUMemoryFromPaths(const char* proc_cgroup_path,
                                   const char* cgroup_root,
                                   const char* proc_status_path,
                                   int64_t physical_ram_bytes,
                                   int64_t total_cpu_memory_bytes) {
  bool read_ok = false;
  int64_t used_bytes = 0;

  std::string cgroup_contents;
  if (cgroup_root && ReadFileToString(proc_cgroup_path, &cgroup_contents)) {
    const CgroupInfo info = ParseProcCgroup(cgroup_contents);
    if (info.version != CgroupVersion::kNone && !info.path.empty() &&
        info.path != "/") {
      const std::optional<int64_t> limit =
          ReadCgroupLimitForInfo(cgroup_root, info);
      int proc_count = 1;
      if (!IsBoundedCgroupLimit(limit, physical_ram_bytes)) {
        const std::string procs_path =
            BuildCgroupFilePath(cgroup_root, info, "cgroup.procs");
        std::string procs_contents;
        if (!procs_path.empty() &&
            ReadFileToString(procs_path.c_str(), &procs_contents)) {
          proc_count = CountCgroupProcs(procs_contents);
        }
      }

      if (IsIsolatedCgroup(info, limit, physical_ram_bytes, proc_count)) {
        const char* usage_file = info.version == CgroupVersion::kV1
                                     ? "memory.usage_in_bytes"
                                     : "memory.current";
        const std::string usage_path =
            BuildCgroupFilePath(cgroup_root, info, usage_file);
        std::string usage_contents;
        int64_t raw_usage_bytes = 0;
        if (!usage_path.empty() &&
            ReadFileToString(usage_path.c_str(), &usage_contents) &&
            ParseStrictNonNegativeInt64(usage_contents, &raw_usage_bytes,
                                        /*clamp_overflow=*/false)) {
          int64_t inactive_file_bytes = 0;
          const std::string stat_path =
              BuildCgroupFilePath(cgroup_root, info, "memory.stat");
          std::string stat_contents;
          if (!stat_path.empty() &&
              ReadFileToString(stat_path.c_str(), &stat_contents)) {
            inactive_file_bytes =
                ParseMemoryStat(stat_contents).ReclaimableInactiveFileBytes();
          }
          used_bytes =
              ComputeWorkingSetBytes(raw_usage_bytes, inactive_file_bytes);
          read_ok = true;
        }
      }
    }
  }

  if (!read_ok) {
    std::string status_contents;
    if (ReadFileToString(proc_status_path, &status_contents)) {
      const int64_t proc_used = ParseProcStatusUsedMemoryBytes(status_contents);
      if (proc_used > 0) {
        used_bytes = proc_used;
        read_ok = true;
      }
    }
  }

  if (!read_ok) {
    return 0;
  }

  used_bytes = std::max<int64_t>(1, used_bytes);
  if (total_cpu_memory_bytes > 0) {
    used_bytes = std::min(total_cpu_memory_bytes, used_bytes);
  }
  return used_bytes;
}

int64_t ComputeMemoryPressureLimitBytes(const char* env_limit_mb,
                                        int64_t total_cpu_memory_bytes) {
  if (env_limit_mb && env_limit_mb[0] != '\0') {
    errno = 0;
    char* endptr = nullptr;
    const long long parsed = std::strtoll(env_limit_mb, &endptr, 0);
    if (endptr != env_limit_mb && TrimWhitespace(endptr).empty() &&
        errno != ERANGE && parsed >= 0) {
      if (parsed == 0) {
        return 0;
      }
      constexpr int64_t kMaxMb = std::numeric_limits<int64_t>::max() / kBytesPerMb;
      const int64_t override_bytes =
          parsed > kMaxMb ? std::numeric_limits<int64_t>::max()
                          : static_cast<int64_t>(parsed) * kBytesPerMb;
      return total_cpu_memory_bytes > 0
                 ? std::min(total_cpu_memory_bytes, override_bytes)
                 : override_bytes;
    }
  }

  const int64_t default_cap_bytes = kDefaultCpuMemoryPressureMb * kBytesPerMb;
  if (total_cpu_memory_bytes <= 0) {
    return default_cap_bytes;
  }
  return std::min(default_cap_bytes,
                  ScalePercentage(total_cpu_memory_bytes, 85));
}

MemoryPressureDecision EvaluateMemoryPressure(int64_t usage_bytes,
                                              int64_t limit_bytes,
                                              int64_t now_us,
                                              MemoryPressureState* state) {
  if (limit_bytes <= 0 || !state) {
    return {false, std::numeric_limits<int64_t>::max()};
  }

  const int64_t recovery_limit_bytes = ScalePercentage(limit_bytes, 90);
  if (usage_bytes < recovery_limit_bytes) {
    state->in_memory_pressure = false;
    state->last_pressure_usage_bytes = 0;
    state->pressure_backoff_seconds = kInitialBackoffSeconds;
    state->next_release_allowed_time_us = 0;
    return {false, kNormalCheckIntervalUs};
  }

  if (usage_bytes <= limit_bytes) {
    return {false, state->in_memory_pressure ? kPressureCheckIntervalUs
                                             : kNormalCheckIntervalUs};
  }

  const bool first_crossing = !state->in_memory_pressure;
  const bool significant_growth =
      !first_crossing &&
      usage_bytes >= state->last_pressure_usage_bytes + kGrowthResetBytes;
  const bool backoff_elapsed =
      !first_crossing && now_us >= state->next_release_allowed_time_us;

  if (first_crossing || significant_growth || backoff_elapsed) {
    if (first_crossing || significant_growth) {
      state->pressure_backoff_seconds = kInitialBackoffSeconds;
    }
    state->in_memory_pressure = true;
    state->last_pressure_usage_bytes = usage_bytes;
    state->next_release_allowed_time_us =
        now_us + state->pressure_backoff_seconds * kMicrosecondsPerSecond;
    state->pressure_backoff_seconds =
        std::min(kMaxBackoffSeconds, state->pressure_backoff_seconds * 2);
    return {true, kPressureCheckIntervalUs};
  }

  return {false, kPressureCheckIntervalUs};
}

}  // namespace rdk
}  // namespace starboard
