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

#include "starboard/crashpad_wrapper/certificates_cache.h"

#include <optional>
#include <string>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace crashpad {
namespace {

// Sets up an empty Evergreen package directory with a content/ssl/certs
// directory, and an empty cache directory to copy the certificates to.
class SyncCACertificatesCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(package_dir_.CreateUniqueTempDir());
    ASSERT_TRUE(cache_dir_.CreateUniqueTempDir());
    certs_path_ =
        package_dir_.GetPath().Append("content").Append("ssl").Append("certs");
    copy_path_ = cache_dir_.GetPath().Append("certs");
    ASSERT_TRUE(base::CreateDirectory(certs_path_));
  }

  void WriteManifest(const std::string& version) {
    ASSERT_TRUE(base::WriteFile(package_dir_.GetPath().Append("manifest.json"),
                                "{\"version\": \"" + version + "\"}"));
  }

  void WriteCertificate(const std::string& name, const std::string& contents) {
    ASSERT_TRUE(base::WriteFile(certs_path_.Append(name), contents));
  }

  std::optional<base::FilePath> Sync(const std::string& install_stamp) {
    return SyncCACertificatesCache(certs_path_.value(),
                                   cache_dir_.GetPath().value(), install_stamp);
  }

  // Sets the modification time of the copy of `name` to a time in the past,
  // so that WasCopiedAgain() can tell whether the next Sync() copies it again.
  void MarkCopy(const std::string& name) {
    ASSERT_TRUE(
        base::TouchFile(copy_path_.Append(name), MarkTime(), MarkTime()));
  }

  bool WasCopiedAgain(const std::string& name) {
    base::File::Info info;
    EXPECT_TRUE(base::GetFileInfo(copy_path_.Append(name), &info));
    return info.last_modified != MarkTime();
  }

  std::string ReadCopy(const std::string& name) {
    std::string contents;
    EXPECT_TRUE(base::ReadFileToString(copy_path_.Append(name), &contents));
    return contents;
  }

  // A day after the epoch, since GetFileInfo() reports an mtime of 0 as a null
  // base::Time, so WasCopiedAgain() would always return true.
  static base::Time MarkTime() {
    return base::Time::UnixEpoch() + base::Days(1);
  }

  base::ScopedTempDir package_dir_;
  base::ScopedTempDir cache_dir_;
  base::FilePath certs_path_;
  base::FilePath copy_path_;
};

TEST_F(SyncCACertificatesCacheTest, CopiesCertificates) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  WriteCertificate("b.0", "certificate b");

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_EQ(ReadCopy("a.0"), "certificate a");
  EXPECT_EQ(ReadCopy("b.0"), "certificate b");
}

TEST_F(SyncCACertificatesCacheTest, ReusesCopyWhenUnchanged) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_FALSE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, CopiesAgainWhenManifestChanges) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");
  WriteManifest("2.0");

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, CopiesAgainWhenInstallStampChanges) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");

  EXPECT_EQ(Sync("install 2"), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, CopiesAgainWhenCertificateNamesChange) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  WriteCertificate("b.0", "certificate b");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");
  ASSERT_TRUE(base::DeleteFile(certs_path_.Append("b.0")));
  WriteCertificate("c.0", "certificate c");

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
  EXPECT_FALSE(base::PathExists(copy_path_.Append("b.0")));
  EXPECT_EQ(ReadCopy("c.0"), "certificate c");
}

TEST_F(SyncCACertificatesCacheTest, CopiesAgainWhenCopiedFileIsMissing) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  WriteCertificate("b.0", "certificate b");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");
  ASSERT_TRUE(base::DeleteFile(copy_path_.Append("b.0")));

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
  EXPECT_EQ(ReadCopy("b.0"), "certificate b");
}

TEST_F(SyncCACertificatesCacheTest, CopiesAgainWhenStampIsMissing) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");
  ASSERT_TRUE(base::DeleteFile(cache_dir_.GetPath().Append("certs.stamp")));

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
  EXPECT_TRUE(base::PathExists(cache_dir_.GetPath().Append("certs.stamp")));
}

TEST_F(SyncCACertificatesCacheTest, RemovesUnexpectedFilesInCopy) {
  WriteManifest("1.0");
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");
  ASSERT_TRUE(base::WriteFile(copy_path_.Append("stale.0"), "stale"));

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_FALSE(base::PathExists(copy_path_.Append("stale.0")));
  EXPECT_TRUE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, ReusesCopyWithoutManifest) {
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync("install 1"), copy_path_);
  MarkCopy("a.0");

  EXPECT_EQ(Sync("install 1"), copy_path_);
  EXPECT_FALSE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, CopiesEveryTimeWithoutManifestOrStamp) {
  WriteCertificate("a.0", "certificate a");
  ASSERT_EQ(Sync(""), copy_path_);
  MarkCopy("a.0");

  EXPECT_EQ(Sync(""), copy_path_);
  EXPECT_TRUE(WasCopiedAgain("a.0"));
}

TEST_F(SyncCACertificatesCacheTest, FailsWithoutCertificates) {
  ASSERT_TRUE(base::DeletePathRecursively(certs_path_));
  EXPECT_EQ(Sync("install 1"), std::nullopt);
}

TEST_F(SyncCACertificatesCacheTest, FailsWithEmptyPaths) {
  WriteCertificate("a.0", "certificate a");
  EXPECT_EQ(
      SyncCACertificatesCache("", cache_dir_.GetPath().value(), "install 1"),
      std::nullopt);
  EXPECT_EQ(SyncCACertificatesCache(certs_path_.value(), "", "install 1"),
            std::nullopt);
}

}  // namespace
}  // namespace crashpad
