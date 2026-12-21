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
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace rdk {
namespace {

constexpr int64_t kKiB = 1024;
constexpr int64_t kMiB = 1024 * kKiB;
constexpr int64_t kSecUs = 1000000;

class TempDir {
 public:
  TempDir() {
    char tmpl[] = "/tmp/rdk_mem_test_XXXXXX";
    char* created = mkdtemp(tmpl);
    if (created) {
      root_ = created;
    }
  }

  ~TempDir() {
    if (root_.empty()) {
      return;
    }
    for (auto it = files_.rbegin(); it != files_.rend(); ++it) {
      unlink(it->c_str());
    }
    for (auto it = dirs_.rbegin(); it != dirs_.rend(); ++it) {
      rmdir(it->c_str());
    }
    rmdir(root_.c_str());
  }

  const std::string& root() const { return root_; }

  std::string WriteFile(const std::string& rel_path,
                        const std::string& contents) {
    const std::string full_path = root_ + "/" + rel_path;
    EnsureParentDirs(rel_path);
    const int fd = open(full_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    EXPECT_GE(fd, 0) << full_path;
    if (fd >= 0) {
      const ssize_t written = write(fd, contents.data(), contents.size());
      EXPECT_EQ(written, static_cast<ssize_t>(contents.size()));
      close(fd);
      files_.push_back(full_path);
    }
    return full_path;
  }

 private:
  void EnsureParentDirs(const std::string& rel_path) {
    size_t pos = 0;
    while ((pos = rel_path.find('/', pos)) != std::string::npos) {
      const std::string dir = root_ + "/" + rel_path.substr(0, pos);
      if (mkdir(dir.c_str(), 0755) == 0) {
        dirs_.push_back(dir);
      }
      ++pos;
    }
  }

  std::string root_;
  std::vector<std::string> dirs_;
  std::vector<std::string> files_;
};

// Verifies /proc/self/cgroup parsing selects v1 memory controllers (including
// co-mounted and hybrid layouts) and falls back to unified cgroup v2.
TEST(MemoryPressureUtilsTest, ParsesCgroupV1HybridAndV2) {
  const CgroupInfo v1 = ParseProcCgroup(
      "11:cpu,cpuacct:/YouTube\n"
      "4:memory:/YouTube\n"
      "0::/user.slice\n");
  EXPECT_EQ(v1.version, CgroupVersion::kV1);
  EXPECT_EQ(v1.path, "/YouTube");

  const CgroupInfo comounted = ParseProcCgroup(
      "0::/system.slice/wpeframework.service\n"
      "3:cpu,memory:/system.slice/wpeframework.service\n");
  EXPECT_EQ(comounted.version, CgroupVersion::kV1);
  EXPECT_EQ(comounted.path, "/system.slice/wpeframework.service");

  const CgroupInfo v2 = ParseProcCgroup("0::/YouTube\n");
  EXPECT_EQ(v2.version, CgroupVersion::kV2);
  EXPECT_EQ(v2.path, "/YouTube");

  const CgroupInfo none = ParseProcCgroup("invalid line\n");
  EXPECT_EQ(none.version, CgroupVersion::kNone);
  EXPECT_TRUE(none.path.empty());
}

// Verifies working-set calculation subtracts reclaimable inactive file cache
// (preferring total_inactive_file and falling back to inactive_file).
TEST(MemoryPressureUtilsTest, ComputesWorkingSetFromMemoryStat) {
  const MemoryStatValues v1_stat = ParseMemoryStat(
      "cache 200000000\n"
      "inactive_file 10000000\n"
      "active_file 40000000\n"
      "total_inactive_file 120000000\n");
  EXPECT_EQ(v1_stat.ReclaimableInactiveFileBytes(), 120000000);
  EXPECT_EQ(ComputeWorkingSetBytes(350000000,
                                   v1_stat.ReclaimableInactiveFileBytes()),
            230000000);

  const MemoryStatValues v2_stat = ParseMemoryStat(
      "anon 180000000\n"
      "file 150000000\n"
      "inactive_file 90000000\n"
      "active_file 60000000\n");
  EXPECT_EQ(v2_stat.ReclaimableInactiveFileBytes(), 90000000);
  EXPECT_EQ(ComputeWorkingSetBytes(280000000,
                                   v2_stat.ReclaimableInactiveFileBytes()),
            190000000);

  // Clamps to >= 0 if inactive_file temporarily exceeds usage.
  EXPECT_EQ(ComputeWorkingSetBytes(1000, 2000), 0);
}

// Verifies isolated cgroup v1 Dobby container reporting subtracts page cache
// while preserving SbSystemGetTotalCPUMemory and NPLB bounds.
TEST(MemoryPressureUtilsTest, CgroupV1IsolatedWorkingSetAndTotal) {
  TempDir tmp;
  const std::string proc_cgroup =
      tmp.WriteFile("proc_cgroup", "4:memory:/YouTube\n");
  const std::string proc_status =
      tmp.WriteFile("proc_status", "VmRSS:\t  123456 kB\nVmSwap:\t    1024 kB\n");
  const std::string cgroup_root = tmp.root() + "/cgroup";
  tmp.WriteFile("cgroup/memory/YouTube/memory.limit_in_bytes",
                std::to_string(400 * kMiB) + "\n");
  tmp.WriteFile("cgroup/memory/YouTube/memory.usage_in_bytes",
                std::to_string(350 * kMiB) + "\n");
  tmp.WriteFile("cgroup/memory/YouTube/memory.stat",
                "inactive_file " + std::to_string(50 * kMiB) + "\n"
                "total_inactive_file " + std::to_string(120 * kMiB) + "\n");
  // Even with >1 PID in a bounded per-app container, isolation holds.
  tmp.WriteFile("cgroup/memory/YouTube/cgroup.procs", "100\n101\n");

  const int64_t physical_ram = 2048 * kMiB;
  const int64_t total = ReadTotalCPUMemoryFromPaths(
      proc_cgroup.c_str(), cgroup_root.c_str(), physical_ram);
  EXPECT_EQ(total, 400 * kMiB);

  const int64_t used = ReadUsedCPUMemoryFromPaths(
      proc_cgroup.c_str(), cgroup_root.c_str(), proc_status.c_str(),
      physical_ram, total);
  EXPECT_EQ(used, 230 * kMiB);
}

// Verifies unified cgroup v2 container reporting reads memory.current,
// memory.max, and inactive_file from memory.stat.
TEST(MemoryPressureUtilsTest, CgroupV2IsolatedWorkingSetAndTotal) {
  TempDir tmp;
  const std::string proc_cgroup = tmp.WriteFile("proc_cgroup", "0::/YouTube\n");
  const std::string proc_status =
      tmp.WriteFile("proc_status", "VmRSS:\t  100000 kB\n");
  const std::string cgroup_root = tmp.root() + "/cgroup";
  tmp.WriteFile("cgroup/YouTube/memory.max", std::to_string(512 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/memory.current",
                std::to_string(340 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/memory.stat",
                "inactive_file " + std::to_string(110 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/cgroup.procs", "42\n");

  const int64_t physical_ram = 2048 * kMiB;
  const int64_t total = ReadTotalCPUMemoryFromPaths(
      proc_cgroup.c_str(), cgroup_root.c_str(), physical_ram);
  EXPECT_EQ(total, 512 * kMiB);

  const int64_t used = ReadUsedCPUMemoryFromPaths(
      proc_cgroup.c_str(), cgroup_root.c_str(), proc_status.c_str(),
      physical_ram, total);
  EXPECT_EQ(used, 230 * kMiB);
}

// Verifies shared multi-process cgroups and root cgroups fall back to
// /proc/self/status (VmRSS + VmSwap) instead of charging sibling daemons.
TEST(MemoryPressureUtilsTest, SharedAndRootCgroupsFallBackToProcStatus) {
  const int64_t physical_ram = 2048 * kMiB;

  // Case 1: v1 shared service slice with unlimited memory and multiple PIDs.
  {
    TempDir tmp;
    const std::string proc_cgroup = tmp.WriteFile(
        "proc_cgroup", "4:memory:/system.slice/wpeframework.service\n");
    const std::string proc_status = tmp.WriteFile(
        "proc_status",
        "Name:\tWPEProcess\n"
        "VmRSS:\t  204800 kB\n"
        "VmSwap:\t   10240 kB\n");
    const std::string cgroup_root = tmp.root() + "/cgroup";
    tmp.WriteFile(
        "cgroup/memory/system.slice/wpeframework.service/memory.limit_in_bytes",
        "9223372036854771712\n");
    tmp.WriteFile(
        "cgroup/memory/system.slice/wpeframework.service/memory.usage_in_bytes",
        std::to_string(750 * kMiB) + "\n");
    tmp.WriteFile(
        "cgroup/memory/system.slice/wpeframework.service/cgroup.procs",
        "100\n200\n300\n");

    const int64_t total = ReadTotalCPUMemoryFromPaths(
        proc_cgroup.c_str(), cgroup_root.c_str(), physical_ram);
    EXPECT_EQ(total, physical_ram);

    const int64_t used = ReadUsedCPUMemoryFromPaths(
        proc_cgroup.c_str(), cgroup_root.c_str(), proc_status.c_str(),
        physical_ram, total);
    EXPECT_EQ(used, (204800 + 10240) * kKiB);
  }

  // Case 2: v2 shared slice with "max" limit and multiple PIDs.
  {
    TempDir tmp;
    const std::string proc_cgroup =
        tmp.WriteFile("proc_cgroup", "0::/system.slice/wpeframework.service\n");
    const std::string proc_status =
        tmp.WriteFile("proc_status", "VmRSS:\t  180000 kB\n");
    const std::string cgroup_root = tmp.root() + "/cgroup";
    tmp.WriteFile("cgroup/system.slice/wpeframework.service/memory.max",
                  "max\n");
    tmp.WriteFile("cgroup/system.slice/wpeframework.service/memory.current",
                  std::to_string(700 * kMiB) + "\n");
    tmp.WriteFile("cgroup/system.slice/wpeframework.service/cgroup.procs",
                  "10\n20\n");

    const int64_t used = ReadUsedCPUMemoryFromPaths(
        proc_cgroup.c_str(), cgroup_root.c_str(), proc_status.c_str(),
        physical_ram, physical_ram);
    EXPECT_EQ(used, 180000 * kKiB);
  }

  // Case 3: root cgroup ("/") always falls back to /proc/self/status.
  {
    TempDir tmp;
    const std::string proc_cgroup = tmp.WriteFile("proc_cgroup", "4:memory:/\n");
    const std::string proc_status =
        tmp.WriteFile("proc_status", "VmRSS:\t  150000 kB\n");
    const std::string cgroup_root = tmp.root() + "/cgroup";
    tmp.WriteFile("cgroup/memory/memory.usage_in_bytes",
                  std::to_string(900 * kMiB) + "\n");
    tmp.WriteFile("cgroup/memory/cgroup.procs", "1\n");

    const int64_t used = ReadUsedCPUMemoryFromPaths(
        proc_cgroup.c_str(), cgroup_root.c_str(), proc_status.c_str(),
        physical_ram, physical_ram);
    EXPECT_EQ(used, 150000 * kKiB);
  }
}

// Verifies NPLB contract bounds: successful reads clamp within [1, total].
TEST(MemoryPressureUtilsTest, PreservesNplbClampingContract) {
  TempDir tmp;
  const std::string proc_cgroup = tmp.WriteFile("proc_cgroup", "0::/YouTube\n");
  const std::string proc_status =
      tmp.WriteFile("proc_status", "VmRSS:\t  100000 kB\n");
  const std::string cgroup_root = tmp.root() + "/cgroup";
  tmp.WriteFile("cgroup/YouTube/memory.max", std::to_string(300 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/memory.current",
                std::to_string(100 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/memory.stat",
                "inactive_file " + std::to_string(150 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/cgroup.procs", "42\n");

  // Working set is 0, clamped to 1 when read succeeded.
  EXPECT_EQ(ReadUsedCPUMemoryFromPaths(proc_cgroup.c_str(), cgroup_root.c_str(),
                                       proc_status.c_str(), 2048 * kMiB,
                                       300 * kMiB),
            1);

  // Working set exceeding total clamps to total.
  tmp.WriteFile("cgroup/YouTube/memory.current",
                std::to_string(350 * kMiB) + "\n");
  tmp.WriteFile("cgroup/YouTube/memory.stat", "inactive_file 0\n");
  EXPECT_EQ(ReadUsedCPUMemoryFromPaths(proc_cgroup.c_str(), cgroup_root.c_str(),
                                       proc_status.c_str(), 2048 * kMiB,
                                       300 * kMiB),
            300 * kMiB);
}

// Verifies CheckMemoryUsage threshold scales to 85% on low-RAM containers,
// caps at 500 MiB on 2+ GB devices, and honors COBALT_CPU_MEM_PRESSURE_IN_MB.
TEST(MemoryPressureUtilsTest, ScalesThresholdForLowRamAndHonorsEnvOverride) {
  // 2 GB device -> capped at 500 MiB.
  EXPECT_EQ(ComputeMemoryPressureLimitBytes(nullptr, 2048 * kMiB), 500 * kMiB);

  // 400 MiB container -> 85% = 340 MiB (proactive before OOM).
  EXPECT_EQ(ComputeMemoryPressureLimitBytes(nullptr, 400 * kMiB), 340 * kMiB);

  // 512 MiB device -> 85% = 435.2 MiB.
  EXPECT_EQ(ComputeMemoryPressureLimitBytes(nullptr, 512 * kMiB),
            (512 * kMiB * 85) / 100);

  // Env override "0" disables checking; positive values honor override.
  EXPECT_EQ(ComputeMemoryPressureLimitBytes("0", 2048 * kMiB), 0);
  EXPECT_EQ(ComputeMemoryPressureLimitBytes("180", 2048 * kMiB), 180 * kMiB);
  EXPECT_EQ(ComputeMemoryPressureLimitBytes("380", 400 * kMiB), 380 * kMiB);
}

// Verifies 90% recovery hysteresis prevents chatter around the threshold.
TEST(MemoryPressureUtilsTest, HysteresisResetsOnlyBelowNinetyPercent) {
  const int64_t limit = 500 * kMiB;
  MemoryPressureState state;

  // Below 90% (< 450 MiB): normal 1s polling, no release.
  MemoryPressureDecision d =
      EvaluateMemoryPressure(400 * kMiB, limit, 1 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 1 * kSecUs);
  EXPECT_FALSE(state.in_memory_pressure);

  // Inside [90%, 100%] before crossing: no release, stays out of pressure.
  d = EvaluateMemoryPressure(475 * kMiB, limit, 2 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 1 * kSecUs);
  EXPECT_FALSE(state.in_memory_pressure);

  // Crosses above limit: fires immediately, polls at 2s.
  d = EvaluateMemoryPressure(510 * kMiB, limit, 3 * kSecUs, &state);
  EXPECT_TRUE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 2 * kSecUs);
  EXPECT_TRUE(state.in_memory_pressure);
  EXPECT_EQ(state.last_pressure_usage_bytes, 510 * kMiB);

  // Drops into 95% (475 MiB): hysteresis keeps in_memory_pressure = true.
  d = EvaluateMemoryPressure(475 * kMiB, limit, 5 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 2 * kSecUs);
  EXPECT_TRUE(state.in_memory_pressure);

  // Bounces back over limit at t=6s (before 3s + 5s = 8s backoff): suppressed.
  d = EvaluateMemoryPressure(512 * kMiB, limit, 6 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 2 * kSecUs);

  // Drops below 90% (449 MiB): resets state completely.
  d = EvaluateMemoryPressure(449 * kMiB, limit, 7 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 1 * kSecUs);
  EXPECT_FALSE(state.in_memory_pressure);
  EXPECT_EQ(state.last_pressure_usage_bytes, 0);
  EXPECT_EQ(state.pressure_backoff_seconds, 5);

  // Re-crossing after full recovery fires immediately again.
  d = EvaluateMemoryPressure(505 * kMiB, limit, 8 * kSecUs, &state);
  EXPECT_TRUE(d.should_release_memory);
  EXPECT_TRUE(state.in_memory_pressure);
}

// Verifies flat plateau triggers exponential backoff (5s -> 10s -> 20s -> 40s
// -> 60s) and >= 8 MiB growth triggers immediately and resets backoff to 5s.
TEST(MemoryPressureUtilsTest, ExponentialBackoffAndEightMibGrowthReset) {
  const int64_t limit = 500 * kMiB;
  MemoryPressureState state;

  std::vector<int64_t> fire_times_sec;
  const int64_t flat_usage = 510 * kMiB;
  for (int64_t t_sec = 0; t_sec <= 200; ++t_sec) {
    const MemoryPressureDecision d =
        EvaluateMemoryPressure(flat_usage, limit, t_sec * kSecUs, &state);
    EXPECT_EQ(d.next_check_delay_us, 2 * kSecUs);
    if (d.should_release_memory) {
      fire_times_sec.push_back(t_sec);
    }
  }

  // Fires at t = 0, +5 (5), +10 (15), +20 (35), +40 (75), +60 (135), +60 (195).
  const std::vector<int64_t> expected_fires = {0, 5, 15, 35, 75, 135, 195};
  EXPECT_EQ(fire_times_sec, expected_fires);

  // Growth < 8 MiB during the 60s backoff window (next allowed at 255s) does
  // not trigger early.
  MemoryPressureDecision d = EvaluateMemoryPressure(
      flat_usage + 8 * kMiB - 1, limit, 200 * kSecUs, &state);
  EXPECT_FALSE(d.should_release_memory);

  // Growth >= 8 MiB fires immediately at t=202s and resets backoff to 5s.
  d = EvaluateMemoryPressure(flat_usage + 8 * kMiB, limit, 202 * kSecUs, &state);
  EXPECT_TRUE(d.should_release_memory);
  EXPECT_EQ(d.next_check_delay_us, 2 * kSecUs);
  EXPECT_EQ(state.last_pressure_usage_bytes, flat_usage + 8 * kMiB);

  // Subsequent flat plateau uses reset 5s backoff (fires at 207s, not 206s).
  d = EvaluateMemoryPressure(flat_usage + 8 * kMiB, limit, 206 * kSecUs,
                             &state);
  EXPECT_FALSE(d.should_release_memory);
  d = EvaluateMemoryPressure(flat_usage + 8 * kMiB, limit, 207 * kSecUs,
                             &state);
  EXPECT_TRUE(d.should_release_memory);
}

}  // namespace
}  // namespace rdk
}  // namespace starboard
