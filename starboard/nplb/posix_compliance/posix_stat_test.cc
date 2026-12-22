// Copyright 2025 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Untested Scenarios:
// 1. EFAULT: `path` or `statbuf` points to an invalid memory address.
// 2. EIO: An I/O error occurred while reading from the filesystem.
// 3. ENOMEM: Insufficient kernel memory was available.

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>

#include "starboard/common/file.h"
#include "starboard/configuration_constants.h"
#include "starboard/nplb/file_helpers.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nplb {
namespace {

constexpr char kTestFileContent[] = "Hello, stat!";

class PosixStatTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir_.IsValid())
        << "ScopedTempDir failed to create directory";

    // Create a file within the test directory.
    file_path_ = temp_dir_.path() + "/the_file.txt";
    int fd = open(file_path_.c_str(), O_CREAT | O_WRONLY, kUserRw);
    ASSERT_NE(fd, -1) << "Failed to create test file: " << strerror(errno);
    ssize_t write_res = write(fd, kTestFileContent, strlen(kTestFileContent));
    ASSERT_EQ(static_cast<unsigned long>(write_res), strlen(kTestFileContent));
    ASSERT_EQ(0, close(fd));

    // Create a symbolic link to the file.
    symlink_path_ = temp_dir_.path() + "/the_symlink";
    ASSERT_EQ(symlink(file_path_.c_str(), symlink_path_.c_str()), 0);
  }

  void TearDown() override {}

  ScopedTempDir temp_dir_;
  std::string file_path_;
  std::string symlink_path_;
};

TEST_F(PosixStatTest, SuccessForFile) {
  struct stat statbuf;
  errno = 0;
  ASSERT_EQ(stat(file_path_.c_str(), &statbuf), 0)
      << "stat failed: " << strerror(errno);

  EXPECT_TRUE(S_ISREG(statbuf.st_mode));
  EXPECT_FALSE(S_ISDIR(statbuf.st_mode));
  EXPECT_EQ(static_cast<size_t>(statbuf.st_size), strlen(kTestFileContent));
}

TEST_F(PosixStatTest, SuccessForDirectory) {
  struct stat statbuf;
  errno = 0;
  ASSERT_EQ(stat(temp_dir_.path().c_str(), &statbuf), 0)
      << "stat failed: " << strerror(errno);

  EXPECT_TRUE(S_ISDIR(statbuf.st_mode));
  EXPECT_FALSE(S_ISREG(statbuf.st_mode));
}

TEST_F(PosixStatTest, SuccessForSymlink) {
  struct stat statbuf;
  errno = 0;
  // stat() follows symbolic links, so this should describe the target file.
  ASSERT_EQ(stat(symlink_path_.c_str(), &statbuf), 0)
      << "stat failed: " << strerror(errno);

  EXPECT_TRUE(S_ISREG(statbuf.st_mode));
  EXPECT_EQ(static_cast<size_t>(statbuf.st_size), strlen(kTestFileContent));
}

// We are not checking st_uid and st_gid since we do not support getuid() and
// getgid().
TEST_F(PosixStatTest, AllFieldsArePopulated) {
  struct stat statbuf;
  time_t current_time = time(NULL);
  ASSERT_NE(current_time, -1);

  errno = 0;
  ASSERT_EQ(stat(file_path_.c_str(), &statbuf), 0)
      << "stat failed: " << strerror(errno);

  // Compare (st_dev, st_ino) against stat() through the symlink (same file)
  // and ensure it differs from the parent directory. Do not require
  // st_dev == parent_statbuf.st_dev: on overlayfs, directories report the
  // overlay device while regular files may report a separate layer device.
  struct stat symlink_statbuf;
  ASSERT_EQ(stat(symlink_path_.c_str(), &symlink_statbuf), 0);

  struct stat parent_statbuf;
  ASSERT_EQ(stat(temp_dir_.path().c_str(), &parent_statbuf), 0);

  // Check device and inode numbers.
  EXPECT_GT(statbuf.st_dev, 0u);
  EXPECT_EQ(statbuf.st_dev, symlink_statbuf.st_dev);
  EXPECT_GT(statbuf.st_ino, 0u);
  EXPECT_EQ(statbuf.st_ino, symlink_statbuf.st_ino);
  EXPECT_TRUE(statbuf.st_dev != parent_statbuf.st_dev ||
              statbuf.st_ino != parent_statbuf.st_ino);

  // Check mode and permissions.
  EXPECT_TRUE(S_ISREG(statbuf.st_mode));
  EXPECT_FALSE(S_ISDIR(statbuf.st_mode));
  EXPECT_EQ(statbuf.st_mode & 0777, kUserRw);

  // Check link count
  EXPECT_EQ(statbuf.st_nlink, 1u);

  // Check file size.
  EXPECT_EQ(static_cast<size_t>(statbuf.st_size), strlen(kTestFileContent));

  // Check block size and block count
  // Sanity check, since these can vary by platform.
  EXPECT_GT(statbuf.st_blksize, 0);
  EXPECT_GE(statbuf.st_blocks, 0);

  // Sanity check for timestamps.
  EXPECT_GT(statbuf.st_atim.tv_sec, 0);
  EXPECT_LE(statbuf.st_atim.tv_sec, current_time);
  EXPECT_GT(statbuf.st_mtim.tv_sec, 0);
  EXPECT_LE(statbuf.st_mtim.tv_sec, current_time);
  EXPECT_GT(statbuf.st_ctim.tv_sec, 0);
  EXPECT_LE(statbuf.st_ctim.tv_sec, current_time);

  // Stricter check for timestamps.
  // Access time should be within 1 seconds of the check.
  EXPECT_NEAR(statbuf.st_atim.tv_sec, current_time, 1);
  // Created time should be within 5 seconds of the check.
  EXPECT_NEAR(statbuf.st_ctim.tv_sec, current_time, 5);
  // For a new file, modification time is after (or equal to) created time.
  EXPECT_GE(statbuf.st_mtim.tv_sec, statbuf.st_ctim.tv_sec);
}

TEST_F(PosixStatTest, NonExistentPathFails) {
  struct stat statbuf;
  std::string non_existent_path = temp_dir_.path() + "/does_not_exist";
  errno = 0;
  EXPECT_EQ(stat(non_existent_path.c_str(), &statbuf), -1);
  EXPECT_EQ(errno, ENOENT);
}

TEST_F(PosixStatTest, EmptyPathFails) {
  struct stat statbuf;
  errno = 0;
  EXPECT_EQ(stat("", &statbuf), -1);
  EXPECT_EQ(errno, ENOENT);
}

TEST_F(PosixStatTest, PathComponentNotDirectoryFails) {
  struct stat statbuf;
  std::string path = file_path_ + "/some_other_dir";
  errno = 0;
  EXPECT_EQ(stat(path.c_str(), &statbuf), -1);
  EXPECT_EQ(errno, ENOTDIR);
}

TEST_F(PosixStatTest, PermissionDeniedFails) {
  // This test will not work correctly if run as root, as root bypasses
  // file permission checks.
  if (geteuid() == 0) {
    GTEST_SKIP() << "Test cannot run as root; permission checks are bypassed.";
  }

  struct stat statbuf;
  std::string protected_dir = temp_dir_.path() + "/protected";
  ASSERT_EQ(mkdir(protected_dir.c_str(), kUserRwx), 0);

  std::string file_in_protected = protected_dir + "/inner_file";
  int fd = open(file_in_protected.c_str(), O_CREAT | O_WRONLY, kUserRw);
  ASSERT_NE(fd, -1);
  ASSERT_EQ(0, close(fd));

  // Remove search (execute) permission from the directory.
  ASSERT_EQ(chmod(protected_dir.c_str(), kUserRw), 0);

  errno = 0;
  EXPECT_EQ(stat(file_in_protected.c_str(), &statbuf), -1);
  EXPECT_EQ(errno, EACCES);

  // Restore permissions for cleanup.
  chmod(protected_dir.c_str(), kUserRwx);
}

TEST_F(PosixStatTest, PathTooLongFails) {
  struct stat statbuf;
  std::string long_name(kSbFileMaxPath + 1, 'c');
  std::string long_path = temp_dir_.path() + "/" + long_name;

  errno = 0;
  EXPECT_EQ(stat(long_path.c_str(), &statbuf), -1);
  EXPECT_EQ(errno, ENAMETOOLONG);
}

TEST_F(PosixStatTest, SymlinkLoopFails) {
  struct stat statbuf;
  std::string link_a_path = temp_dir_.path() + "/link_a";
  std::string link_b_path = temp_dir_.path() + "/link_b";

  ASSERT_EQ(symlink(link_b_path.c_str(), link_a_path.c_str()), 0);
  ASSERT_EQ(symlink(link_a_path.c_str(), link_b_path.c_str()), 0);

  errno = 0;
  EXPECT_EQ(stat(link_a_path.c_str(), &statbuf), -1);
  EXPECT_EQ(errno, ELOOP);
}

}  // namespace
}  // namespace nplb
