// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "base/base_switches.h"
#include "base/command_line.h"
#include "base/strings/string_number_conversions.h"
#include "base/test/scoped_feature_list.h"
#include "cobalt/app/cobalt_main_delegate.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/common/shell_switches.h"
#include "cobalt_switch_defaults.h"
#include "content/public/common/content_switches.h"
#include "gpu/command_buffer/service/gpu_switches.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/config/gpu_switches.h"
#include "media/base/media_switches.h"
#include "sandbox/policy/switches.h"
#include "starboard/configuration_constants.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/switches.h"
#include "ui/gl/gl_switches.h"

namespace cobalt {
namespace {

bool HasSwitch(const CommandLinePreprocessor& cmd_line_pxr,
               const char* switch_str) {
  return cmd_line_pxr.get_cmd_line_for_test().HasSwitch(switch_str);
}

std::string GetSwitchValue(const CommandLinePreprocessor& cmd_line_pxr,
                           const char* switch_str) {
  if (HasSwitch(cmd_line_pxr, switch_str)) {
    return cmd_line_pxr.get_cmd_line_for_test().GetSwitchValueASCII(switch_str);
  }
  return "";
}

TEST(CobaltSwitchDefaultsTest, MergeDisabledFeatures) {
  const auto input_argv = std::to_array<const char*>(
      {"PROGRAM", "--disable-features=PersistentOriginTrials"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string disabled_features =
      GetSwitchValue(cmd_line_pxr, ::switches::kDisableFeatures);
  EXPECT_EQ(std::string("PersistentOriginTrials,Vulkan"), disabled_features);
}

TEST(CobaltSwitchDefaultsTest, MergeEnabledFeatures) {
  const auto input_argv =
      std::to_array<const char*>({"PROGRAM", "--enable-features=UseFoo"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string enabled_features =
      GetSwitchValue(cmd_line_pxr, ::switches::kEnableFeatures);
  EXPECT_EQ(std::string("UseFoo,SmallerInterestArea, "
                        "ReclaimPrepaintTilesWhenIdle, "
                        "ReclaimOldPrepaintTiles, "
                        "WebAudioRemoveAudioDestinationResampler, "
                        "DomStorageSmartFlushing"),
            enabled_features);
}

// Verifies the Starboard release startup journey where Cobalt relies on
// Chromium's default ANGLE no-error context handling instead of forcing
// DefaultEnableANGLEValidation on every compositor GL call.
TEST(CobaltSwitchDefaultsTest, DoesNotForceEnableANGLEValidationByDefault) {
  const auto input_argv = std::to_array<const char*>({"PROGRAM"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string enabled_features =
      GetSwitchValue(cmd_line_pxr, ::switches::kEnableFeatures);
  EXPECT_EQ(enabled_features.find("DefaultEnableANGLEValidation"),
            std::string::npos);
}

TEST(CobaltSwitchDefaultsTest, MergeEnabledBlinkFeatures) {
  const auto input_argv =
      std::to_array<const char*>({"PROGRAM", "--enable-blink-features=UseFoo"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  EXPECT_EQ(std::string("UseFoo,PreciseMemoryInfo,UseLowQualityInterpolation"),
            GetSwitchValue(cmd_line_pxr, ::switches::kEnableBlinkFeatures));
}

TEST(CobaltSwitchDefaultsTest, MergeJavaScriptFlags) {
  const auto input_argv =
      std::to_array<const char*>({"PROGRAM", "--js-flags=--expose-gc"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  // V8 flags are last-wins, so defaults are prepended and the caller's flags
  // come last.
  EXPECT_EQ(std::string("--no-decommit-pooled-pages --no-concurrent-marking,"
                        "--expose-gc"),
            GetSwitchValue(cmd_line_pxr, blink::switches::kJavaScriptFlags));
}

TEST(CobaltSwitchDefaultsTest, ConsistentWindowSizes) {
  const auto input_argv = std::to_array<const char*>({
      "PROGRAM",
      "--window-size=1280,1024",
  });
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string content_shell_size =
      (GetSwitchValue(cmd_line_pxr, ::switches::kContentShellHostWindowSize));
  EXPECT_EQ(std::string("1280x1024"), content_shell_size);
}

TEST(CobaltSwitchDefaultsTest, ConsistentWindowSizesOverride) {
  const auto input_argv = std::to_array<const char*>({
      "PROGRAM",
      "--window-size=1280,1024",
      "--content-shell-host-window-size=1920x1080",
  });
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string content_shell_size =
      (GetSwitchValue(cmd_line_pxr, ::switches::kContentShellHostWindowSize));
  EXPECT_EQ(std::string("1280x1024"), content_shell_size);
}

TEST(CobaltSwitchDefaultsTest, GfxAngleOverride) {
  const auto input_argv = std::to_array<const char*>({
      "PROGRAM",
      "--use-angle=swiftshader",
  });
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::string use_angle_setting =
      GetSwitchValue(cmd_line_pxr, ::switches::kUseANGLE);
  EXPECT_EQ(std::string("swiftshader"), use_angle_setting);
  // Note: This swiftshader argument being respected by the defaults is required
  // for running in Forge environments.
}

TEST(CobaltSwitchDefaultsTest, AlwaysEnabledSwitches) {
  const auto input_argv = std::to_array<const char*>({"PROGRAM"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  std::vector<const char*> always_on_switches{
      ::switches::kSingleProcess,
      ::switches::kIgnoreGpuBlocklist,
      sandbox::policy::switches::kNoSandbox,
      ::switches::kHideScrollbars,
  };

  for (const auto& switch_key : always_on_switches) {
    EXPECT_TRUE(HasSwitch(cmd_line_pxr, switch_key));
  }
  // Other default switches are subject to changes later down the line.
}

TEST(CobaltSwitchDefaultsTest, StartupURLSwitch) {
  const auto input_argv = std::to_array<const char*>({
      "PROGRAM",
      "--url=foo",
  });
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  EXPECT_EQ("foo", cmd_line_pxr.get_startup_url_for_test());
  EXPECT_EQ("foo", GetSwitchValue(cmd_line_pxr, cobalt::switches::kInitialURL));
}

TEST(CobaltSwitchDefaultsTest, StartupURLSwitchAndArg) {
  const auto input_argv =
      std::to_array<const char*>({"PROGRAM", "--url=foo", "bar"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  EXPECT_EQ("bar", cmd_line_pxr.get_startup_url_for_test());
  EXPECT_EQ("bar", GetSwitchValue(cmd_line_pxr, cobalt::switches::kInitialURL));
}

TEST(CobaltSwitchDefaultsTest, StartupURLArg) {
  const auto input_argv = std::to_array<const char*>({"PROGRAM", "data:,"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  EXPECT_EQ("data:,", cmd_line_pxr.get_startup_url_for_test());
  EXPECT_EQ("data:,",
            GetSwitchValue(cmd_line_pxr, cobalt::switches::kInitialURL));
}

TEST(CobaltSwitchDefaultsTest, StartupURLDefault) {
  const auto input_argv = std::to_array<const char*>({"PROGRAM"});
  const int input_argc = static_cast<int>(input_argv.size());
  CommandLinePreprocessor cmd_line_pxr(input_argc, input_argv.data());

  EXPECT_EQ("https://www.youtube.com/tv",
            cmd_line_pxr.get_startup_url_for_test());
  EXPECT_EQ("", GetSwitchValue(cmd_line_pxr, cobalt::switches::kInitialURL));
}

// CobaltMainDelegate::ApplyGpuShaderDiskCache.
base::CommandLine ApplyGpuShaderDiskCache(bool is_visible) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line, is_visible);
  return command_line;
}

bool DiskCacheEnabled(const base::CommandLine& command_line) {
  return !command_line.HasSwitch(::switches::kDisableGpuShaderDiskCache);
}

TEST(GpuShaderDiskCacheTest, PreloadLaunchEnablesGrShaderCacheOnly) {
  const base::CommandLine command_line =
      ApplyGpuShaderDiskCache(/*is_visible=*/false);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_TRUE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
}

TEST(GpuShaderDiskCacheTest, PreloadLaunchSetsDefaultCacheSize) {
  const base::CommandLine command_line =
      ApplyGpuShaderDiskCache(/*is_visible=*/false);
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
}

TEST(GpuShaderDiskCacheTest, PreloadLaunchRespectsExplicitCacheSize) {
  constexpr char kExplicitSizeKB[] = "512";
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB,
                                 kExplicitSizeKB);
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line,
                                              /*is_visible=*/false);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            kExplicitSizeKB);
}

TEST(GpuShaderDiskCacheTest, VisibleLaunchLeavesCacheDisabled) {
  const base::CommandLine command_line =
      ApplyGpuShaderDiskCache(/*is_visible=*/true);
  EXPECT_FALSE(DiskCacheEnabled(command_line));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuDiskCacheSizeKB));
}

// Verifies the interactive Starboard launch journey when
// kCobaltGpuShaderDiskCache is disabled and preload-only caching is also
// disabled via CLI: visible launches keep GPU shader disk caching disabled.
TEST(GpuShaderDiskCacheTest,
     VisibleLaunchWithDisableSwitchLeavesCacheDisabled) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line,
                                              /*is_visible=*/true);
  EXPECT_FALSE(DiskCacheEnabled(command_line));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuDiskCacheSizeKB));
}

// Verifies the preload startup journey where an oversized GPU shader cache CLI
// switch exceeds the platform's DIR_CACHE budget and is reset to the 2048 KB
// default before GPU initialization.
TEST(GpuShaderDiskCacheTest, OverBudgetExplicitCacheSizeResetsToDefault) {
  const uint32_t over_budget_kb = std::max<uint32_t>(
      8192u, (kSbMaxSystemPathCacheDirectorySize / 1024u) + 1024u);
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB,
                                 base::NumberToString(over_budget_kb));
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line,
                                              /*is_visible=*/false);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
}

TEST(GpuShaderDiskCacheTest, PreloadLaunchUsesProvidedResolvedQuotas) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "512");
  CobaltContentBrowserClient::CacheQuotas resolved_quotas;
  resolved_quotas.gpu_shader_cache_bytes = 1024u * 1024;
  CobaltMainDelegate::ApplyGpuShaderDiskCache(
      &command_line, /*is_visible=*/false, resolved_quotas);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            "1024");
}

TEST(GpuShaderDiskCacheTest, InvalidCacheSizeResetsToDefault) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "not_a_num");
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line,
                                              /*is_visible=*/false);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
}

TEST(GpuShaderDiskCacheTest, DisableSwitchLeavesCacheDisabled) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  command_line.AppendSwitch(::switches::kDisablePreloadGpuShaderDiskCache);
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&command_line,
                                              /*is_visible=*/false);
  EXPECT_FALSE(DiskCacheEnabled(command_line));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
  EXPECT_FALSE(command_line.HasSwitch(::switches::kGpuDiskCacheSizeKB));
}

// Verifies the interactive Starboard launch journey when
// kCobaltGpuShaderDiskCache is enabled: visible launches keep GrShaderCache
// disk persistence enabled with the default 2048 KB cap, even if preload-only
// shader caching is disabled.
TEST(GpuShaderDiskCacheTest, FeatureEnablesGrShaderCacheOnVisibleLaunch) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);

  const base::CommandLine command_line =
      ApplyGpuShaderDiskCache(/*is_visible=*/true);
  EXPECT_TRUE(DiskCacheEnabled(command_line));
  EXPECT_TRUE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
  EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
            base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));

  base::CommandLine with_disable_preload(base::CommandLine::NO_PROGRAM);
  with_disable_preload.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
  with_disable_preload.AppendSwitch(
      ::switches::kDisablePreloadGpuShaderDiskCache);
  CobaltMainDelegate::ApplyGpuShaderDiskCache(&with_disable_preload,
                                              /*is_visible=*/true);
  EXPECT_TRUE(DiskCacheEnabled(with_disable_preload));
  EXPECT_TRUE(
      with_disable_preload.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
  EXPECT_EQ(
      with_disable_preload.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
      base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
}

// Verifies the background preload launch journey when
// kCobaltGpuShaderDiskCache is enabled: preload launches keep GrShaderCache
// disk persistence enabled (both with and without
// --disable-preload-gpu-shader-disk-cache) and honor custom feature size_kb
// parameters and explicit CLI overrides.
TEST(GpuShaderDiskCacheTest, FeatureEnablesGrShaderCacheOnPreloadLaunch) {
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(::features::kCobaltGpuShaderDiskCache);

    const base::CommandLine command_line =
        ApplyGpuShaderDiskCache(/*is_visible=*/false);
    EXPECT_TRUE(DiskCacheEnabled(command_line));
    EXPECT_TRUE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
    EXPECT_EQ(
        command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
        base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));

    base::CommandLine with_disable_preload(base::CommandLine::NO_PROGRAM);
    with_disable_preload.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
    with_disable_preload.AppendSwitch(
        ::switches::kDisablePreloadGpuShaderDiskCache);
    CobaltMainDelegate::ApplyGpuShaderDiskCache(&with_disable_preload,
                                                /*is_visible=*/false);
    EXPECT_TRUE(DiskCacheEnabled(with_disable_preload));
    EXPECT_TRUE(
        with_disable_preload.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
    EXPECT_EQ(
        with_disable_preload.GetSwitchValueASCII(
            ::switches::kGpuDiskCacheSizeKB),
        base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
  }
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});

    const base::CommandLine command_line =
        ApplyGpuShaderDiskCache(/*is_visible=*/false);
    EXPECT_TRUE(DiskCacheEnabled(command_line));
    EXPECT_TRUE(command_line.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
    EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
              "1024");

    base::CommandLine with_disable_and_cli(base::CommandLine::NO_PROGRAM);
    with_disable_and_cli.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
    with_disable_and_cli.AppendSwitch(
        ::switches::kDisablePreloadGpuShaderDiskCache);
    with_disable_and_cli.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB,
                                           "512");
    CobaltMainDelegate::ApplyGpuShaderDiskCache(&with_disable_and_cli,
                                                /*is_visible=*/false);
    EXPECT_TRUE(DiskCacheEnabled(with_disable_and_cli));
    EXPECT_TRUE(
        with_disable_and_cli.HasSwitch(::switches::kGpuShaderDiskCacheGrOnly));
    EXPECT_EQ(with_disable_and_cli.GetSwitchValueASCII(
                  ::switches::kGpuDiskCacheSizeKB),
              "512");
  }
}

// Verifies the interactive Starboard launch journey when
// kCobaltGpuShaderDiskCache is configured with custom cache sizes:
// within-budget feature parameters and CLI overrides apply, while oversized
// values reset to the 2048 KB default to stay inside Starboard's DIR_CACHE
// budget.
TEST(GpuShaderDiskCacheTest, FeatureVisibleLaunchRespectsSizeParamAndBudget) {
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name, "1024"}});

    const base::CommandLine command_line =
        ApplyGpuShaderDiskCache(/*is_visible=*/true);
    EXPECT_TRUE(DiskCacheEnabled(command_line));
    EXPECT_EQ(command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
              "1024");

    base::CommandLine explicit_override(base::CommandLine::NO_PROGRAM);
    explicit_override.AppendSwitch(::switches::kDisableGpuShaderDiskCache);
    explicit_override.AppendSwitchASCII(::switches::kGpuDiskCacheSizeKB, "512");
    CobaltMainDelegate::ApplyGpuShaderDiskCache(&explicit_override,
                                                /*is_visible=*/true);
    EXPECT_TRUE(DiskCacheEnabled(explicit_override));
    EXPECT_EQ(
        explicit_override.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
        "512");
  }
  {
    const uint32_t over_budget_kb = std::max<uint32_t>(
        8192u, (kSbMaxSystemPathCacheDirectorySize / 1024u) + 1024u);
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        ::features::kCobaltGpuShaderDiskCache,
        {{::features::kCobaltGpuShaderDiskCacheSizeKb.name,
          base::NumberToString(over_budget_kb)}});

    const base::CommandLine command_line =
        ApplyGpuShaderDiskCache(/*is_visible=*/true);
    EXPECT_TRUE(DiskCacheEnabled(command_line));
    EXPECT_EQ(
        command_line.GetSwitchValueASCII(::switches::kGpuDiskCacheSizeKB),
        base::NumberToString(CobaltMainDelegate::kGrShaderDiskCacheSizeKB));
  }
}

}  // namespace
}  // namespace cobalt
