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

#ifndef THIRD_PARTY_STARBOARD_RDK_SHARED_MEMORY_PRESSURE_UTILS_H_
#define THIRD_PARTY_STARBOARD_RDK_SHARED_MEMORY_PRESSURE_UTILS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace starboard {
namespace rdk {

enum class CgroupVersion {
  kNone,
  kV1,
  kV2,
};

struct CgroupInfo {
  CgroupVersion version = CgroupVersion::kNone;
  std::string path;
};

struct MemoryStatValues {
  int64_t total_inactive_file_bytes = -1;
  int64_t inactive_file_bytes = -1;

  int64_t ReclaimableInactiveFileBytes() const {
    if (total_inactive_file_bytes >= 0) {
      return total_inactive_file_bytes;
    }
    return inactive_file_bytes >= 0 ? inactive_file_bytes : 0;
  }
};

struct MemoryPressureState {
  bool in_memory_pressure = false;
  int64_t last_pressure_usage_bytes = 0;
  int64_t pressure_backoff_seconds = 5;
  int64_t next_release_allowed_time_us = 0;
};

struct MemoryPressureDecision {
  bool should_release_memory = false;
  int64_t next_check_delay_us = 1000000;
};

// Parses /proc/self/cgroup text, preferring a v1 memory controller line and
// falling back to a unified v2 ("0::") line.
CgroupInfo ParseProcCgroup(std::string_view contents);

// Builds the sysfs cgroup file path for |file_name| under |cgroup_root|.
// Returns an empty string if |info| has no valid cgroup path.
std::string BuildCgroupFilePath(std::string_view cgroup_root,
                                const CgroupInfo& info,
                                std::string_view file_name);

// Parses a cgroup memory limit file ("memory.limit_in_bytes" or "memory.max").
// Returns std::nullopt when absent, invalid, non-positive, or "max".
std::optional<int64_t> ParseCgroupLimitBytes(std::string_view text);

// Returns true when |limit_bytes| represents a concrete limit strictly smaller
// than |physical_ram_bytes|.
bool IsBoundedCgroupLimit(std::optional<int64_t> limit_bytes,
                          int64_t physical_ram_bytes);

// Counts distinct positive PIDs in a cgroup.procs file.
int CountCgroupProcs(std::string_view contents);

// Determines whether Cobalt is running in a dedicated per-app cgroup rather
// than the root or a shared multi-process cgroup.
bool IsIsolatedCgroup(const CgroupInfo& info,
                      std::optional<int64_t> limit_bytes,
                      int64_t physical_ram_bytes,
                      int proc_count);

// Parses total_inactive_file and inactive_file from cgroup memory.stat.
MemoryStatValues ParseMemoryStat(std::string_view contents);

// Computes cgroup working set bytes by subtracting reclaimable inactive file
// cache, clamped to >= 0.
int64_t ComputeWorkingSetBytes(int64_t usage_bytes,
                               int64_t inactive_file_bytes);

// Parses VmRSS + VmSwap (in bytes) from /proc/self/status text. Returns 0 if
// VmRSS cannot be parsed.
int64_t ParseProcStatusUsedMemoryBytes(std::string_view contents);

// Reads total available CPU memory (minimum of cgroup limit and physical RAM)
// from the specified proc/cgroup paths.
int64_t ReadTotalCPUMemoryFromPaths(const char* proc_cgroup_path,
                                    const char* cgroup_root,
                                    int64_t physical_ram_bytes);

// Reads used CPU memory from an isolated cgroup working set or falls back to
// /proc/self/status VmRSS + VmSwap when shared/root. Clamps successful reads
// to [1, total_cpu_memory_bytes] when |total_cpu_memory_bytes| > 0.
int64_t ReadUsedCPUMemoryFromPaths(const char* proc_cgroup_path,
                                   const char* cgroup_root,
                                   const char* proc_status_path,
                                   int64_t physical_ram_bytes,
                                   int64_t total_cpu_memory_bytes);

// Computes the CPU memory pressure limit in bytes, honoring |env_limit_mb|
// (where "0" disables checking) or scaling to 85% of |total_cpu_memory_bytes|
// capped at 500 MiB.
int64_t ComputeMemoryPressureLimitBytes(const char* env_limit_mb,
                                        int64_t total_cpu_memory_bytes);

// Evaluates hysteresis (< 90% reset) and growth-gated exponential backoff
// (5s -> 10s -> 20s -> 40s -> 60s, reset on >= 8 MiB growth) for RDK memory
// pressure checks.
MemoryPressureDecision EvaluateMemoryPressure(int64_t usage_bytes,
                                              int64_t limit_bytes,
                                              int64_t now_us,
                                              MemoryPressureState* state);

}  // namespace rdk
}  // namespace starboard

#endif  // THIRD_PARTY_STARBOARD_RDK_SHARED_MEMORY_PRESSURE_UTILS_H_
