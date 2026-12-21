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

#include "starboard/android/shared/file_internal.h"

#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

std::string AssetPath(const std::string& relative_path) {
  return std::string(g_app_assets_dir) + relative_path;
}

// Returns the path of a non-empty asset directory.
std::optional<std::string> FindAssetDir() {
  for (const std::string& name : ListAndroidAssetDir(g_app_assets_dir)) {
    const std::string path = AssetPath("/" + name);
    if (!ListAndroidAssetDir(path.c_str()).empty()) {
      return path;
    }
  }
  return std::nullopt;
}

// Returns the path of an asset file in `dir`.
std::optional<std::string> FindAssetFile(const std::string& dir) {
  for (const std::string& name : ListAndroidAssetDir(dir.c_str())) {
    const std::string path = dir + "/" + name;
    if (ListAndroidAssetDir(path.c_str()).empty()) {
      return path;
    }
  }
  return std::nullopt;
}

TEST(FileInternalTest, ListAndroidAssetDirReturnsEmptyForMissingPaths) {
  EXPECT_TRUE(ListAndroidAssetDir(nullptr).empty());
  EXPECT_TRUE(ListAndroidAssetDir("").empty());
  EXPECT_TRUE(ListAndroidAssetDir("/non_asset/path").empty());
  EXPECT_TRUE(ListAndroidAssetDir(AssetPath("/missing.ttf").c_str()).empty());
  EXPECT_TRUE(
      ListAndroidAssetDir(AssetPath("/missing_dir/file").c_str()).empty());
  EXPECT_TRUE(ListAndroidAssetDir(AssetPath("/missing_dir/.").c_str()).empty());
  EXPECT_TRUE(
      ListAndroidAssetDir(AssetPath("/missing_dir/..").c_str()).empty());
  EXPECT_TRUE(ListAndroidAssetDir(AssetPath("//missing_dir/").c_str()).empty());
}

TEST(FileInternalTest, ListAndroidAssetDirSkipsJniCallForMissingNames) {
  ASSERT_FALSE(ListAndroidAssetDir(g_app_assets_dir).empty());
  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());

  const int calls = GetAndroidAssetDirListCallsForTesting();
  EXPECT_TRUE(ListAndroidAssetDir(AssetPath("/missing.ttf").c_str()).empty());
  EXPECT_TRUE(
      ListAndroidAssetDir(AssetPath("/missing_dir/file").c_str()).empty());
  EXPECT_TRUE(ListAndroidAssetDir((*dir + "/missing.ttf").c_str()).empty());
  EXPECT_EQ(calls, GetAndroidAssetDirListCallsForTesting());
}

TEST(FileInternalTest, ListAndroidAssetDirCachesDirectories) {
  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());
  const std::vector<std::string> entries = ListAndroidAssetDir(dir->c_str());

  const int calls = GetAndroidAssetDirListCallsForTesting();
  EXPECT_EQ(entries, ListAndroidAssetDir(dir->c_str()));
  EXPECT_EQ(calls, GetAndroidAssetDirListCallsForTesting());
}

TEST(FileInternalTest, ListAndroidAssetDirListsNonCanonicalPaths) {
  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());
  EXPECT_EQ(ListAndroidAssetDir(dir->c_str()),
            ListAndroidAssetDir((*dir + "/").c_str()));
}

TEST(FileInternalTest, ListAndroidAssetDirDoesNotCacheFiles) {
  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());
  const std::optional<std::string> file = FindAssetFile(*dir);
  ASSERT_TRUE(file.has_value());

  const int calls = GetAndroidAssetDirListCallsForTesting();
  EXPECT_TRUE(ListAndroidAssetDir(file->c_str()).empty());
  EXPECT_EQ(calls + 1, GetAndroidAssetDirListCallsForTesting());
  EXPECT_TRUE(ListAndroidAssetDir(file->c_str()).empty());
  EXPECT_EQ(calls + 2, GetAndroidAssetDirListCallsForTesting());
}

TEST(FileInternalTest, OpenAndroidAssetReturnsNullForAssetRoot) {
  EXPECT_EQ(nullptr, OpenAndroidAsset(g_app_assets_dir));
  EXPECT_EQ(nullptr, OpenAndroidAsset(AssetPath("/").c_str()));

  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());
  const std::optional<std::string> file = FindAssetFile(*dir);
  ASSERT_TRUE(file.has_value());

  // End the string after the root, with a real asset name after the NUL.
  // Code that reads past the NUL opens that asset.
  std::string root_then_asset = *file;
  root_then_asset[strlen(g_app_assets_dir)] = '\0';
  AAsset* asset = OpenAndroidAsset(root_then_asset.c_str());
  if (asset != nullptr) {
    AAsset_close(asset);
  }
  EXPECT_EQ(nullptr, asset);
}

TEST(FileInternalTest, OpenAndroidAssetOpensFiles) {
  const std::optional<std::string> dir = FindAssetDir();
  ASSERT_TRUE(dir.has_value());
  const std::optional<std::string> file = FindAssetFile(*dir);
  ASSERT_TRUE(file.has_value());

  AAsset* asset = OpenAndroidAsset(file->c_str());
  ASSERT_NE(nullptr, asset);
  AAsset_close(asset);
}

}  // namespace
}  // namespace starboard
