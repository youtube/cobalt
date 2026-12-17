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

#include "gin/v8_initializer.h"

#include "base/features.h"
#include "base/test/scoped_feature_list.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace gin {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(V8InitializerCobaltCompilationProfileTest, DisabledEmitsNoFlags) {
  base::test::ScopedFeatureList features;
  features.InitAndDisableFeature(base::features::kCobaltV8CompilationProfile);

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              IsEmpty());
}

TEST(V8InitializerCobaltCompilationProfileTest,
     EnabledWithDefaultsEmitsNoFlags) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile, {});

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              IsEmpty());
}

TEST(V8InitializerCobaltCompilationProfileTest,
     ExplicitDefaultTierAndFalseFlushEmitNoFlags) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "default"},
          {"v8_flush_baseline_code", "false"},
          {"v8_flush_code_old_time_seconds", "0"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              IsEmpty());
}

TEST(V8InitializerCobaltCompilationProfileTest, MaglevPlusFlush) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "maglev"},
          {"v8_flush_baseline_code", "true"},
          {"v8_flush_code_old_time_seconds", "30"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              ElementsAre("--no-jitless", "--no-disable-optimizing-compilers",
                          "--sparkplug", "--maglev", "--no-turbofan",
                          "--flush-baseline-code", "--flush-code-based-on-time",
                          "--bytecode-old-time=30"));
}

TEST(V8InitializerCobaltCompilationProfileTest, FullJitPlusFlushDefaultTier) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_flush_baseline_code", "true"},
          {"v8_flush_code_old_time_seconds", "30"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              ElementsAre("--flush-baseline-code", "--flush-code-based-on-time",
                          "--bytecode-old-time=30"));
}

TEST(V8InitializerCobaltCompilationProfileTest, ExplicitFullTier) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "full"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              ElementsAre("--no-jitless", "--no-disable-optimizing-compilers",
                          "--sparkplug", "--maglev", "--turbofan"));
  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/false),
              ElementsAre("--no-jitless", "--no-disable-optimizing-compilers",
                          "--sparkplug", "--turbofan"));
}

TEST(V8InitializerCobaltCompilationProfileTest, SparkplugWithAndWithoutMaglev) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "sparkplug"},
          {"v8_flush_baseline_code", "true"},
          {"v8_flush_code_old_time_seconds", "15"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              ElementsAre("--no-jitless", "--no-disable-optimizing-compilers",
                          "--sparkplug", "--no-maglev", "--no-turbofan",
                          "--flush-baseline-code", "--flush-code-based-on-time",
                          "--bytecode-old-time=15"));
  EXPECT_THAT(
      V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
          /*has_jit=*/true, /*has_maglev=*/false),
      ElementsAre("--no-jitless", "--no-disable-optimizing-compilers",
                  "--sparkplug", "--no-turbofan", "--flush-baseline-code",
                  "--flush-code-based-on-time", "--bytecode-old-time=15"));
}

TEST(V8InitializerCobaltCompilationProfileTest,
     JitlessSkipsBaselineFlushButAllowsTimeBasedBytecodeFlush) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "jitless"},
          {"v8_flush_baseline_code", "true"},
          {"v8_flush_code_old_time_seconds", "30"},
      });

  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/true),
              ElementsAre("--jitless", "--flush-code-based-on-time",
                          "--bytecode-old-time=30"));
}

TEST(V8InitializerCobaltCompilationProfileTest,
     MaglevIgnoredWithoutMaglevSupportDoesNotDisableTurbofan) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      base::features::kCobaltV8CompilationProfile,
      {
          {"v8_compiler_tier", "maglev"},
          {"v8_flush_baseline_code", "true"},
          {"v8_flush_code_old_time_seconds", "30"},
      });

  // On builds without Maglev (e.g. 32-bit x86), must NOT pass --no-turbofan
  // (which would silently degrade the device to Sparkplug-only). Flushing still
  // applies cleanly.
  EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                  /*has_jit=*/true, /*has_maglev=*/false),
              ElementsAre("--flush-baseline-code", "--flush-code-based-on-time",
                          "--bytecode-old-time=30"));
}

TEST(V8InitializerCobaltCompilationProfileTest,
     JitlessBuildSkipsAllTierFlagsAndBaselineFlush) {
  for (const char* tier : {"jitless", "sparkplug", "maglev", "full"}) {
    base::test::ScopedFeatureList features;
    features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltV8CompilationProfile,
        {
            {"v8_compiler_tier", tier},
            {"v8_flush_baseline_code", "true"},
            {"v8_flush_code_old_time_seconds", "30"},
        });

    EXPECT_THAT(
        V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
            /*has_jit=*/false, /*has_maglev=*/false),
        ElementsAre("--flush-code-based-on-time", "--bytecode-old-time=30"))
        << "tier=" << tier;
  }
}

TEST(V8InitializerCobaltCompilationProfileTest,
     InvalidTierAndInvalidFlushTimeAreIgnored) {
  for (const char* bad_time : {"-10", "0", "abc"}) {
    base::test::ScopedFeatureList features;
    features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltV8CompilationProfile,
        {
            {"v8_compiler_tier", "nonexistent_tier"},
            {"v8_flush_code_old_time_seconds", bad_time},
        });

    EXPECT_THAT(V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
                    /*has_jit=*/true, /*has_maglev=*/true),
                IsEmpty())
        << "bad_time=" << bad_time;
  }
}

TEST(V8InitializerCobaltCompilationProfileTest, FlushTimeClampedToUint16Max) {
  {
    base::test::ScopedFeatureList features;
    features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltV8CompilationProfile,
        {{"v8_flush_code_old_time_seconds", "65535"}});

    EXPECT_THAT(
        V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
            /*has_jit=*/true, /*has_maglev=*/true),
        ElementsAre("--flush-code-based-on-time", "--bytecode-old-time=65535"));
  }
  {
    base::test::ScopedFeatureList features;
    features.InitAndEnableFeatureWithParameters(
        base::features::kCobaltV8CompilationProfile,
        {{"v8_flush_code_old_time_seconds", "100000"}});

    EXPECT_THAT(
        V8Initializer::GetCobaltV8CompilationProfileFlagsForTesting(
            /*has_jit=*/true, /*has_maglev=*/true),
        ElementsAre("--flush-code-based-on-time", "--bytecode-old-time=65535"));
  }
}

}  // namespace
}  // namespace gin
