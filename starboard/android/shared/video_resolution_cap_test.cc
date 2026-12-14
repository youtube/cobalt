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

#include "starboard/android/shared/video_resolution_cap.h"

#include <chrono>
#include <optional>
#include <thread>

#include "starboard/shared/starboard/media/mime_supportability_cache.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

constexpr char kTestMime[] =
    "video/webm; codecs=\"vp9\"; width=3840; height=2160";

class ScopedMimeSupportabilityCacheEnabled {
 public:
  ScopedMimeSupportabilityCacheEnabled()
      : was_enabled_(MimeSupportabilityCache::GetInstance()->IsEnabled()) {
    MimeSupportabilityCache::GetInstance()->SetCacheEnabled(true);
  }

  ScopedMimeSupportabilityCacheEnabled(
      const ScopedMimeSupportabilityCacheEnabled&) = delete;
  ScopedMimeSupportabilityCacheEnabled& operator=(
      const ScopedMimeSupportabilityCacheEnabled&) = delete;

  ~ScopedMimeSupportabilityCacheEnabled() {
    MimeSupportabilityCache::GetInstance()->ClearCachedMimeSupportabilities();
    MimeSupportabilityCache::GetInstance()->SetCacheEnabled(was_enabled_);
  }

 private:
  const bool was_enabled_;
};

class VideoResolutionCapTest : public ::testing::Test {
 protected:
  void SetUp() override { DeactivateVideoResolutionCapForTesting(); }
  void TearDown() override { DeactivateVideoResolutionCapForTesting(); }
};

TEST_F(VideoResolutionCapTest, InactiveByDefault) {
  EXPECT_EQ(GetVideoResolutionCap(), std::nullopt);
}

TEST_F(VideoResolutionCapTest, ActiveAfterActivate) {
  ActivateVideoResolutionCap(10'000'000);
  EXPECT_EQ(GetVideoResolutionCap(), kVideoResolutionCapSize);
}

TEST_F(VideoResolutionCapTest, ExpiresAfterDuration) {
  ActivateVideoResolutionCap(30'000);

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(GetVideoResolutionCap(), std::nullopt);
  EXPECT_EQ(GetVideoResolutionCapExpiryTimeUsForTesting(), 0);
}

TEST_F(VideoResolutionCapTest, ReactivationExtendsDuration) {
  ActivateVideoResolutionCap(1'000'000);
  const int64_t first_expiry_time_us =
      GetVideoResolutionCapExpiryTimeUsForTesting();

  ActivateVideoResolutionCap(10'000'000);

  EXPECT_GT(GetVideoResolutionCapExpiryTimeUsForTesting(),
            first_expiry_time_us);
  EXPECT_EQ(GetVideoResolutionCap(), kVideoResolutionCapSize);
}

TEST_F(VideoResolutionCapTest,
       ActivationAndExpiryClearMimeSupportabilityCache) {
  ScopedMimeSupportabilityCacheEnabled scoped_cache;
  MimeSupportabilityCache* cache = MimeSupportabilityCache::GetInstance();

  cache->CacheMimeSupportability(kTestMime, kSupportabilitySupported);
  ASSERT_EQ(cache->GetMimeSupportability(kTestMime).supportability,
            kSupportabilitySupported);

  ActivateVideoResolutionCap(30'000);
  EXPECT_EQ(cache->GetMimeSupportability(kTestMime).supportability,
            kSupportabilityUnknown);

  cache->CacheMimeSupportability(kTestMime, kSupportabilityNotSupported);
  ASSERT_EQ(cache->GetMimeSupportability(kTestMime).supportability,
            kSupportabilityNotSupported);

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(GetVideoResolutionCap(), std::nullopt);
  EXPECT_EQ(cache->GetMimeSupportability(kTestMime).supportability,
            kSupportabilityUnknown);

  // Subsequent queries after deactivation do not clear the cache again.
  cache->CacheMimeSupportability(kTestMime, kSupportabilitySupported);
  EXPECT_EQ(GetVideoResolutionCap(), std::nullopt);
  EXPECT_EQ(cache->GetMimeSupportability(kTestMime).supportability,
            kSupportabilitySupported);
}

}  // namespace
}  // namespace starboard
