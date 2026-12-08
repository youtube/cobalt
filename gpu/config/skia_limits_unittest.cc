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

#include "gpu/config/skia_limits.h"

#include "base/feature_list.h"
#include "base/test/scoped_feature_list.h"
#include "gpu/config/gpu_finch_features.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace gpu {
namespace {

constexpr size_t kOneMb = 1024 * 1024;

TEST(CobaltGaneshResourceCacheLimitTest, DisabledByDefaultKeeps2Mb) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitWithEmptyFeatureAndFieldTrialLists();

  EXPECT_FALSE(base::FeatureList::IsEnabled(
      ::features::kCobaltGaneshResourceCacheLimit));
  EXPECT_EQ(GetCobaltLowEndGaneshResourceCacheBytes(), 2 * kOneMb);
}

TEST(CobaltGaneshResourceCacheLimitTest, EnabledDefaultsTo16Mb) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitAndEnableFeature(
      ::features::kCobaltGaneshResourceCacheLimit);

  EXPECT_EQ(GetCobaltLowEndGaneshResourceCacheBytes(), 16 * kOneMb);
}

TEST(CobaltGaneshResourceCacheLimitTest, UsesFeatureParam) {
  base::test::ScopedFeatureList scoped_features;
  scoped_features.InitAndEnableFeatureWithParameters(
      ::features::kCobaltGaneshResourceCacheLimit,
      {{::features::kCobaltGaneshResourceCacheLimitMb.name, "8"}});

  EXPECT_EQ(GetCobaltLowEndGaneshResourceCacheBytes(), 8 * kOneMb);
}

TEST(CobaltGaneshResourceCacheLimitTest, NonPositiveParamKeeps2Mb) {
  for (const char* value : {"0", "-1"}) {
    base::test::ScopedFeatureList scoped_features;
    scoped_features.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGaneshResourceCacheLimit,
        {{::features::kCobaltGaneshResourceCacheLimitMb.name, value}});

    EXPECT_EQ(GetCobaltLowEndGaneshResourceCacheBytes(), 2 * kOneMb) << value;
  }
}

// 4096 and INT_MAX would wrap around a 32-bit size_t without the cap.
TEST(CobaltGaneshResourceCacheLimitTest, ParamIsCappedAt256Mb) {
  for (const char* value : {"256", "257", "4096", "2147483647"}) {
    base::test::ScopedFeatureList scoped_features;
    scoped_features.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGaneshResourceCacheLimit,
        {{::features::kCobaltGaneshResourceCacheLimitMb.name, value}});

    EXPECT_EQ(GetCobaltLowEndGaneshResourceCacheBytes(), 256 * kOneMb)
        << value;
  }
}

}  // namespace
}  // namespace gpu
