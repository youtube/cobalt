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

#include "base/files/file.h"
#include "build/build_config.h"
#include "content/browser/renderer_host/render_process_host_impl.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_COBALT) && (BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || \
                             BUILDFLAG(IS_COBALT_HERMETIC_BUILD))
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/strings/stringprintf.h"
#endif

namespace content {
namespace {

#if BUILDFLAG(IS_COBALT)

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || \
    BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
class ScopedEnvVar {
 public:
  ScopedEnvVar(std::string name, const std::string& value)
      : env_(base::Environment::Create()),
        name_(std::move(name)),
        previous_value_(env_->GetVar(name_)) {
    env_->SetVar(name_, value);
  }

  ScopedEnvVar(const ScopedEnvVar&) = delete;
  ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

  ~ScopedEnvVar() {
    if (previous_value_.has_value()) {
      env_->SetVar(name_, *previous_value_);
    } else {
      env_->UnSetVar(name_);
    }
  }

 private:
  std::unique_ptr<base::Environment> env_;
  std::string name_;
  std::optional<std::string> previous_value_;
};

bool IsPathOnDiskBackedFilesystem(const base::FilePath& path) {
  std::string mountinfo;
  if (!base::ReadFileToString(base::FilePath("/proc/self/mountinfo"),
                              &mountinfo)) {
    return false;
  }
  struct stat st = {};
  if (stat(path.value().c_str(), &st) != 0) {
    return false;
  }
  const unsigned int dev_major = major(st.st_dev);
  const unsigned int dev_minor = minor(st.st_dev);
  const std::string dev_token =
      base::StringPrintf(" %u:%u ", dev_major, dev_minor);
  if (mountinfo.find(dev_token) == std::string::npos) {
    return false;
  }
  return !RenderProcessHostImpl::
      IsDeviceOnRamBackedFilesystemInMountInfoForTesting(dev_major, dev_minor,
                                                         mountinfo);
}
#endif

// On memory-constrained Linux and embedded TV devices where /tmp is backed by
// tmpfs or ramfs, handing a temporary swap file to blink::DiskDataAllocator
// writes parked strings and images back into RAM instead of persistent disk.
// These unit tests cover the user journey of launching a renderer on such a
// device and verifying that Cobalt detects RAM-backed filesystems accurately
// and withholds RAM-backed swap files when enabled while preserving normal
// behavior when disabled or when /tmp is disk-backed.

TEST(RenderProcessHostSwapFileCobaltTest,
     MountInfoParserDetectsRamBackedFilesystems) {
  constexpr char kSampleMountInfo[] =
      "33 2 253:1 / / rw,relatime shared:1 - ext4 /dev/root rw\n"
      "34 28 0:28 / /dev/shm rw,nosuid,nodev shared:4 - tmpfs tmpfs rw\n"
      "35 33 0:29 / /tmp rw,nosuid - tmpfs tmpfs rw\n"
      "36 33 0:30 / /ram rw shared:5 master:2 - ramfs ramfs rw\n"
      "37 33 0:31 / /dev/hugepages rw - hugetlbfs hugetlbfs rw\n"
      "38 33 0:32 / /merged rw,relatime shared:7 - overlay overlay rw\n"
      "39 33 0:33 /my\\040root /mnt/my\\040tmp\\040dir rw - tmpfs tmpfs rw\n"
      "40 33 0:34 / - rw - ext4 /dev/sda1 rw\n"
      "41 33 0:35 / /short rw -\n"
      "42 33 0:36 / /missing_sep rw tmpfs tmpfs rw\n"
      "43 33 0:37 / /crlf rw - tmpfs tmpfs rw\r\n"
      "\n"
      "malformed line\n";

  // RAM-backed filesystems with and without optional fields, escaped spaces,
  // and CRLF endings.
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 28, kSampleMountInfo));
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 29, kSampleMountInfo));
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 30, kSampleMountInfo));
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 31, kSampleMountInfo));
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 33, kSampleMountInfo));
  EXPECT_TRUE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 37, kSampleMountInfo));

  // Disk-backed and overlay filesystems return false.
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          253, 1, kSampleMountInfo));
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 32, kSampleMountInfo));

  // A "-" token appearing in field 4 (mountpoint) before index 6 must not be
  // mistaken for the optional-fields separator.
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 34, kSampleMountInfo));

  // Malformed entries (trailing separator with no fstype, missing separator,
  // non-matching or prefix-colliding major:minor, and empty input) fail open.
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 35, kSampleMountInfo));
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 36, kSampleMountInfo));
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 2, kSampleMountInfo));
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          99, 99, kSampleMountInfo));
  EXPECT_FALSE(
      RenderProcessHostImpl::IsDeviceOnRamBackedFilesystemInMountInfoForTesting(
          0, 28, ""));
}

TEST(RenderProcessHostSwapFileCobaltTest, InvalidFileReturnsFalse) {
  EXPECT_FALSE(RenderProcessHostImpl::IsFileOnRamBackedFilesystemForTesting(
      base::File()));
}

TEST(RenderProcessHostSwapFileCobaltTest, DetectsDevShmAsRamBacked) {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || \
    BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
  base::ScopedTempDir shm_dir;
  if (!shm_dir.CreateUniqueTempDirUnderPath(base::FilePath("/dev/shm"))) {
    GTEST_SKIP() << "/dev/shm is not writable in this environment.";
  }

  base::FilePath shm_path;
  ASSERT_TRUE(base::CreateTemporaryFileInDir(shm_dir.GetPath(), &shm_path));
  base::File shm_file(
      shm_path, base::File::FLAG_CREATE_ALWAYS | base::File::FLAG_READ |
                    base::File::FLAG_WRITE | base::File::FLAG_DELETE_ON_CLOSE);
  ASSERT_TRUE(shm_file.IsValid());
  EXPECT_TRUE(
      RenderProcessHostImpl::IsFileOnRamBackedFilesystemForTesting(shm_file));

  // Also verify a regular file on a non-RAM-backed filesystem when one is
  // available in the test environment.
  base::ScopedTempDir disk_dir;
  bool have_disk_dir = disk_dir.CreateUniqueTempDir() &&
                       IsPathOnDiskBackedFilesystem(disk_dir.GetPath());
  if (!have_disk_dir) {
    if (disk_dir.IsValid()) {
      ASSERT_TRUE(disk_dir.Delete());
    }
    base::FilePath home_dir = base::GetHomeDir();
    if (!home_dir.empty() && IsPathOnDiskBackedFilesystem(home_dir)) {
      have_disk_dir = disk_dir.CreateUniqueTempDirUnderPath(home_dir);
    }
  }
  if (have_disk_dir) {
    base::FilePath disk_path;
    ASSERT_TRUE(base::CreateTemporaryFileInDir(disk_dir.GetPath(), &disk_path));
    base::File disk_file(disk_path, base::File::FLAG_CREATE_ALWAYS |
                                        base::File::FLAG_READ |
                                        base::File::FLAG_WRITE |
                                        base::File::FLAG_DELETE_ON_CLOSE);
    ASSERT_TRUE(disk_file.IsValid());
    EXPECT_FALSE(RenderProcessHostImpl::IsFileOnRamBackedFilesystemForTesting(
        disk_file));
  }
#else
  GTEST_SKIP() << "/dev/shm tmpfs detection applies to Linux and Evergreen.";
#endif
}

TEST(RenderProcessHostSwapFileCobaltTest,
     CreateSwapFileWithholdsRamBackedTmpDirWhenEnabled) {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS) || \
    BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
  base::ScopedTempDir shm_dir;
  if (!shm_dir.CreateUniqueTempDirUnderPath(base::FilePath("/dev/shm"))) {
    GTEST_SKIP() << "/dev/shm is not writable in this environment.";
  }

  {
    ScopedEnvVar tmpdir_override("TMPDIR", shm_dir.GetPath().value());

    base::File withheld =
        RenderProcessHostImpl::CreateSwapFileForRendererForTesting(
            /*skip_ram_backed=*/true);
    EXPECT_FALSE(withheld.IsValid());
    EXPECT_TRUE(base::IsDirectoryEmpty(shm_dir.GetPath()));

    base::File allowed =
        RenderProcessHostImpl::CreateSwapFileForRendererForTesting(
            /*skip_ram_backed=*/false);
    EXPECT_TRUE(allowed.IsValid());
  }

  // Also verify that a disk-backed TMPDIR still produces a valid swap file
  // when RAM-backed skipping is enabled.
  base::ScopedTempDir disk_dir;
  if (disk_dir.CreateUniqueTempDir() &&
      IsPathOnDiskBackedFilesystem(disk_dir.GetPath())) {
    ScopedEnvVar tmpdir_override("TMPDIR", disk_dir.GetPath().value());
    base::File disk_swap =
        RenderProcessHostImpl::CreateSwapFileForRendererForTesting(
            /*skip_ram_backed=*/true);
    EXPECT_TRUE(disk_swap.IsValid());
  }
#else
  GTEST_SKIP()
      << "/dev/shm tmpfs swap-file test applies to Linux and Evergreen.";
#endif
}

#endif  // BUILDFLAG(IS_COBALT)

}  // namespace
}  // namespace content
