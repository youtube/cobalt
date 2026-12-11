// Copyright 2019 The Cobalt Authors. All Rights Reserved.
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

#include <string.h>

#include <cmath>
#include <cstdint>

#include "build/build_config.h"
#include "starboard/extension/accessibility.h"
#include "starboard/extension/configuration.h"
#include "starboard/extension/crash_handler.h"
#include "starboard/extension/experimental/experimental_features.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/extension/features.h"
#include "starboard/extension/font.h"
#include "starboard/extension/free_space.h"
#include "starboard/extension/graphics.h"
#include "starboard/extension/ifa.h"
#include "starboard/extension/installation_manager.h"
#include "starboard/extension/javascript_cache.h"
#include "starboard/extension/loader_app_metrics.h"
#include "starboard/extension/low_memory_kill.h"
#include "starboard/extension/media_session.h"
#include "starboard/extension/memory_mapped_file.h"
#include "starboard/extension/native_stability.h"
#include "starboard/extension/platform_info.h"
#include "starboard/extension/platform_service.h"
#include "starboard/extension/player_settings.h"
#include "starboard/extension/system_info.h"
#include "starboard/extension/updater_notification.h"
#include "starboard/extension/url_fetcher_observer.h"
#include "starboard/system.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {

TEST(ExtensionTest, PlatformService) {
  typedef CobaltExtensionPlatformServiceApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionPlatformServiceName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 3u);
  EXPECT_NE(extension_api->Has, nullptr);
  EXPECT_NE(extension_api->Open, nullptr);
  EXPECT_NE(extension_api->Close, nullptr);
  EXPECT_NE(extension_api->Send, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, Graphics) {
  typedef CobaltExtensionGraphicsApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionGraphicsName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 6u);

  EXPECT_NE(extension_api->GetMaximumFrameIntervalInMilliseconds, nullptr);
  float maximum_frame_interval =
      extension_api->GetMaximumFrameIntervalInMilliseconds();
  EXPECT_FALSE(std::isnan(maximum_frame_interval));

  if (extension_api->version >= 2) {
    EXPECT_NE(extension_api->GetMinimumFrameIntervalInMilliseconds, nullptr);
    float minimum_frame_interval =
        extension_api->GetMinimumFrameIntervalInMilliseconds();
    EXPECT_GT(minimum_frame_interval, 0);
  }

  if (extension_api->version >= 3) {
    EXPECT_NE(extension_api->IsMapToMeshEnabled, nullptr);
  }

  if (extension_api->version >= 4) {
    EXPECT_NE(extension_api->ShouldClearFrameOnShutdown, nullptr);
    float clear_color_r, clear_color_g, clear_color_b, clear_color_a;
    if (extension_api->ShouldClearFrameOnShutdown(
            &clear_color_r, &clear_color_g, &clear_color_b, &clear_color_a)) {
      EXPECT_GE(clear_color_r, 0.0f);
      EXPECT_LE(clear_color_r, 1.0f);
      EXPECT_GE(clear_color_g, 0.0f);
      EXPECT_LE(clear_color_g, 1.0f);
      EXPECT_GE(clear_color_b, 0.0f);
      EXPECT_LE(clear_color_b, 1.0f);
      EXPECT_GE(clear_color_a, 0.0f);
      EXPECT_LE(clear_color_a, 1.0f);
    }
  }

  if (extension_api->version >= 5) {
    EXPECT_NE(extension_api->GetMapToMeshColorAdjustments, nullptr);
    EXPECT_NE(extension_api->GetRenderRootTransform, nullptr);
  }

  if (extension_api->version >= 6) {
    EXPECT_NE(extension_api->ReportFullyDrawn, nullptr);
  }

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, InstallationManager) {
  typedef CobaltExtensionInstallationManagerApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionInstallationManagerName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 3u);
  EXPECT_NE(extension_api->GetCurrentInstallationIndex, nullptr);
  EXPECT_NE(extension_api->MarkInstallationSuccessful, nullptr);
  EXPECT_NE(extension_api->RequestRollForwardToInstallation, nullptr);
  EXPECT_NE(extension_api->GetInstallationPath, nullptr);
  EXPECT_NE(extension_api->SelectNewInstallationIndex, nullptr);
  EXPECT_NE(extension_api->GetAppKey, nullptr);
  EXPECT_NE(extension_api->GetMaxNumberInstallations, nullptr);
  EXPECT_NE(extension_api->ResetInstallation, nullptr);
  EXPECT_NE(extension_api->Reset, nullptr);
  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, Configuration) {
  typedef CobaltExtensionConfigurationApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionConfigurationName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 3u);
  EXPECT_NE(extension_api->CobaltUserOnExitStrategy, nullptr);
  EXPECT_NE(extension_api->CobaltRenderDirtyRegionOnly, nullptr);
  EXPECT_NE(extension_api->CobaltEglSwapInterval, nullptr);
  EXPECT_NE(extension_api->CobaltFallbackSplashScreenUrl, nullptr);
  EXPECT_NE(extension_api->CobaltEnableQuic, nullptr);
  EXPECT_NE(extension_api->CobaltSkiaCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltOffscreenTargetCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltEncodedImageCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltImageCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltLocalTypefaceCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltRemoteTypefaceCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltMeshCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltSoftwareSurfaceCacheSizeInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltImageCacheCapacityMultiplierWhenPlayingVideo,
            nullptr);
  EXPECT_NE(extension_api->CobaltSkiaGlyphAtlasWidth, nullptr);
  EXPECT_NE(extension_api->CobaltSkiaGlyphAtlasHeight, nullptr);
  EXPECT_NE(extension_api->CobaltJsGarbageCollectionThresholdInBytes, nullptr);
  EXPECT_NE(extension_api->CobaltReduceCpuMemoryBy, nullptr);
  EXPECT_NE(extension_api->CobaltReduceGpuMemoryBy, nullptr);
  EXPECT_NE(extension_api->CobaltGcZeal, nullptr);
  if (extension_api->version >= 2) {
    EXPECT_NE(extension_api->CobaltFallbackSplashScreenTopics, nullptr);
  }

  if (extension_api->version >= 3) {
    EXPECT_NE(extension_api->CobaltCanStoreCompiledJavascript, nullptr);
  }

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, MediaSession) {
  typedef CobaltExtensionMediaSessionApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionMediaSessionName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->OnMediaSessionStateChanged, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, CrashHandler) {
  typedef CobaltExtensionCrashHandlerApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionCrashHandlerName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 4u);
  EXPECT_NE(extension_api->OverrideCrashpadAnnotations, nullptr);

  if (extension_api->version >= 2) {
    EXPECT_NE(extension_api->SetString, nullptr);
  }

  if (extension_api->version >= 3) {
    EXPECT_NE(extension_api->RegisterSetStringCallback, nullptr);
  }

  if (extension_api->version >= 4) {
    EXPECT_NE(extension_api->DumpWithoutCrashing, nullptr);
    EXPECT_NE(extension_api->RegisterDumpWithoutCrashingCallback, nullptr);
  }

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, Font) {
  typedef CobaltExtensionFontApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionFontName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetPathFallbackFontDirectory, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, JavaScriptCache) {
  typedef CobaltExtensionJavaScriptCacheApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionJavaScriptCacheName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetCachedScript, nullptr);
  EXPECT_NE(extension_api->ReleaseCachedScriptData, nullptr);
  EXPECT_NE(extension_api->StoreCachedScript, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, UrlFetcherObserver) {
  typedef CobaltExtensionUrlFetcherObserverApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionUrlFetcherObserverName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->FetcherCreated, nullptr);
  EXPECT_NE(extension_api->FetcherDestroyed, nullptr);
  EXPECT_NE(extension_api->StartURLRequest, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, UpdaterNotification) {
  typedef CobaltExtensionUpdaterNotificationApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionUpdaterNotificationName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->UpdaterState, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, MemoryMappedFile) {
  typedef CobaltExtensionMemoryMappedFileApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionMemoryMappedFileName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->MemoryMapFile, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, FreeSpace) {
  typedef CobaltExtensionFreeSpaceApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionFreeSpaceName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->MeasureFreeSpace, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, PlatformInfo) {
  typedef CobaltExtensionPlatformInfoApi ExtensionApi;
  const char* kExtensionName = kCobaltExtensionPlatformInfoName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 2u);
  EXPECT_NE(extension_api->GetFirmwareVersionDetails, nullptr);
  EXPECT_NE(extension_api->GetOsExperience, nullptr);
  EXPECT_NE(extension_api->GetCoreServicesVersion, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, Ifa) {
  typedef StarboardExtensionIfaApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionIfaName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetAdvertisingId, nullptr);
  EXPECT_NE(extension_api->GetLimitAdTracking, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, PlayerSettings) {
  typedef StarboardExtensionPlayerSettingsApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionPlayerSettingsName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->SetMaxVideoInputSizeForCurrentThread, nullptr);
  EXPECT_NE(extension_api->SetMaxVideoResolutionForCurrentThread, nullptr);
  EXPECT_NE(extension_api->SetVideoSurfaceViewForCurrentThread, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, PlayerMetrics) {
  constexpr size_t kExpectedSbPlayerInfoSize = alignof(double) == 8 ? 72 : 64;
  static_assert(sizeof(SbPlayerInfo) == kExpectedSbPlayerInfoSize,
                "SbPlayerInfo ABI layout must remain unchanged");
  static_assert(kStarboardExtensionPresentedFramesAccuracyUnknown == 0 &&
                    kStarboardExtensionPresentedFramesAccuracyExact == 1 &&
                    kStarboardExtensionPresentedFramesAccuracyLowerBound == 2,
                "Presented-frames accuracy enum values must remain monotonic");

  typedef StarboardExtensionPlayerMetricsApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionPlayerMetricsName;
  EXPECT_STREQ(kExtensionName,
               "dev.starboard.extension.experimental.PlayerMetrics");

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
#if BUILDFLAG(IS_ANDROID)
  ASSERT_NE(extension_api, nullptr)
      << "PlayerMetrics extension must be registered on Android";
#else
  EXPECT_EQ(extension_api, nullptr)
      << "PlayerMetrics extension must not be registered off Android";
  if (!extension_api) {
    GTEST_SKIP() << "PlayerMetrics extension is not supported on this platform";
  }
#endif  // BUILDFLAG(IS_ANDROID)

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetVideoFrameMetrics, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";

  uint64_t decoded = 111;
  bool has_decoded = true;
  uint64_t presented = 222;
  bool has_presented = true;
  uint8_t presented_accuracy =
      kStarboardExtensionPresentedFramesAccuracyLowerBound;
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      kSbPlayerInvalid, &decoded, &has_decoded, &presented, &has_presented,
      &presented_accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  // Create a valid audio-only SbPlayer so null-pointer guards are exercised
  // past the SbPlayerIsValid(player) check and audio-only rejection is
  // verified.
  static const uint8_t kAacAudioSpecificConfig[2] = {0x11, 0x90};
  SbPlayerCreationParam param = {};
  param.audio_stream_info.codec = kSbMediaAudioCodecAac;
  param.audio_stream_info.mime = "audio/mp4; codecs=\"mp4a.40.2\"";
  param.audio_stream_info.number_of_channels = 2;
  param.audio_stream_info.samples_per_second = 48000;
  param.audio_stream_info.bits_per_sample = 16;
  param.audio_stream_info.audio_specific_config = kAacAudioSpecificConfig;
  param.audio_stream_info.audio_specific_config_size =
      sizeof(kAacAudioSpecificConfig);
  param.video_stream_info.codec = kSbMediaVideoCodecNone;
  param.video_stream_info.mime = "";
  param.video_stream_info.max_video_capabilities = "";
  param.drm_system = kSbDrmSystemInvalid;
  param.output_mode = kSbPlayerOutputModePunchOut;
  param.output_mode = SbPlayerGetPreferredOutputMode(&param);
  ASSERT_NE(param.output_mode, kSbPlayerOutputModeInvalid);

  auto deallocate_func = [](SbPlayer, void*, const void*) {};
  auto decoder_status_func = [](SbPlayer, void*, SbMediaType,
                                SbPlayerDecoderState, int) {};
  auto player_status_func = [](SbPlayer, void*, SbPlayerState, int) {};
  auto player_error_func = [](SbPlayer, void*, SbPlayerError, const char*) {};

  auto* experimental_features_extension = static_cast<
      const StarboardExtensionExperimentalFeaturesConfigurationApi*>(
      SbSystemGetExtension(
          kStarboardExtensionExperimentalFeaturesConfigurationName));
  if (experimental_features_extension &&
      experimental_features_extension->version >= 1) {
    StarboardExtensionExperimentalFeatures features = {nullptr, 0};
    experimental_features_extension->SetExperimentalFeaturesForCurrentThread(
        &features);
  }

  SbPlayer audio_player = SbPlayerCreate(
      kSbWindowInvalid, &param, deallocate_func, decoder_status_func,
      player_status_func, player_error_func, /*context=*/nullptr,
      /*provider=*/nullptr);
  ASSERT_TRUE(SbPlayerIsValid(audio_player));

  auto reset_sentinels = [&]() {
    decoded = 123;
    has_decoded = true;
    presented = 456;
    has_presented = true;
    presented_accuracy = kStarboardExtensionPresentedFramesAccuracyLowerBound;
  };

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      audio_player, nullptr, &has_decoded, &presented, &has_presented,
      &presented_accuracy));
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      audio_player, &decoded, nullptr, &presented, &has_presented,
      &presented_accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      audio_player, &decoded, &has_decoded, nullptr, &has_presented,
      &presented_accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      audio_player, &decoded, &has_decoded, &presented, nullptr,
      &presented_accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(audio_player, &decoded,
                                                   &has_decoded, &presented,
                                                   &has_presented, nullptr));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);

  reset_sentinels();
  EXPECT_FALSE(extension_api->GetVideoFrameMetrics(
      audio_player, &decoded, &has_decoded, &presented, &has_presented,
      &presented_accuracy));
  EXPECT_EQ(decoded, 0u);
  EXPECT_FALSE(has_decoded);
  EXPECT_EQ(presented, 0u);
  EXPECT_FALSE(has_presented);
  EXPECT_EQ(presented_accuracy,
            kStarboardExtensionPresentedFramesAccuracyUnknown);

  SbPlayerDestroy(audio_player);
}

TEST(ExtensionTest, ExperimentalFeatures) {
  typedef StarboardExtensionExperimentalFeaturesConfigurationApi ExtensionApi;
  const char* kExtensionName =
      kStarboardExtensionExperimentalFeaturesConfigurationName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_NE(extension_api->SetExperimentalFeaturesForCurrentThread, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, LoaderAppMetrics) {
  typedef StarboardExtensionLoaderAppMetricsApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionLoaderAppMetricsName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 3u);
  EXPECT_NE(extension_api->SetCrashpadInstallationStatus, nullptr);
  EXPECT_NE(extension_api->GetCrashpadInstallationStatus, nullptr);

  if (extension_api->version >= 2) {
    EXPECT_NE(extension_api->SetElfLibraryStoredCompressed, nullptr);
    EXPECT_NE(extension_api->GetElfLibraryStoredCompressed, nullptr);

    EXPECT_NE(extension_api->SetElfLoadDurationMicroseconds, nullptr);
    EXPECT_NE(extension_api->GetElfLoadDurationMicroseconds, nullptr);

    EXPECT_NE(extension_api->SetElfDecompressionDurationMicroseconds, nullptr);
    EXPECT_NE(extension_api->GetElfDecompressionDurationMicroseconds, nullptr);

    EXPECT_NE(extension_api->RecordUsedCpuBytesDuringElfLoad, nullptr);
    EXPECT_NE(extension_api->GetMaxSampledUsedCpuBytesDuringElfLoad, nullptr);
  }

  if (extension_api->version >= 3) {
    EXPECT_NE(extension_api->SetSlotSelectionStatus, nullptr);
    EXPECT_NE(extension_api->GetSlotSelectionStatus, nullptr);
  }

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, CobaltAccessibilityExtension) {
  typedef StarboardExtensionAccessibilityApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionAccessibilityName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetTextToSpeechSettings, nullptr);
  EXPECT_NE(extension_api->GetDisplaySettings, nullptr);
  EXPECT_NE(extension_api->GetCaptionSettings, nullptr);
  EXPECT_NE(extension_api->SetCaptionsEnabled, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, StarboardSystemInfoExtension) {
  typedef StarboardExtensionSystemInfoApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionSystemInfoName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->GetAppStartWithAndroidFix, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, StarboardFeaturesExtension) {
  typedef StarboardExtensionFeaturesApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionFeaturesName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->InitializeStarboardFeatures, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, NativeStabilityExtension) {
  typedef StarboardExtensionNativeStabilityApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionNativeStabilityName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_EQ(extension_api->version, 1u);
  EXPECT_NE(extension_api->ReadReports, nullptr);
  EXPECT_NE(extension_api->RegisterReadReportsCallback, nullptr);

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

TEST(ExtensionTest, LowMemoryKillExtension) {
  typedef StarboardExtensionLowMemoryKillApi ExtensionApi;
  const char* kExtensionName = kStarboardExtensionLowMemoryKillName;

  const ExtensionApi* extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  if (!extension_api) {
    return;
  }

  EXPECT_STREQ(extension_api->name, kExtensionName);
  EXPECT_GE(extension_api->version, 1u);
  EXPECT_LE(extension_api->version, 2u);
  ASSERT_NE(extension_api->WasLowMemoryKilled, nullptr);

  bool was_low_memory_killed = extension_api->WasLowMemoryKilled();
  EXPECT_EQ(extension_api->WasLowMemoryKilled(), was_low_memory_killed)
      << "WasLowMemoryKilled() should return the same result across multiple "
         "calls";

  if (extension_api->version >= 2) {
    ASSERT_NE(extension_api->GetLowMemoryKillDetails, nullptr);
    EXPECT_FALSE(extension_api->GetLowMemoryKillDetails(nullptr));

    const SbLowMemoryKillDetails kSentinelDetails = {
        123456789,
        kSbLowMemoryKillForegroundStatusForeground,
        kSbLowMemoryKillPressureSourceCobalt,
        100,
        200,
        300,
        400,
        "sentinel reason",
    };
    auto expect_details_eq = [](const SbLowMemoryKillDetails& expected,
                                const SbLowMemoryKillDetails& actual) {
      EXPECT_EQ(actual.timestamp_posix_usec, expected.timestamp_posix_usec);
      EXPECT_EQ(actual.foreground_status, expected.foreground_status);
      EXPECT_EQ(actual.pressure_source, expected.pressure_source);
      EXPECT_EQ(actual.system_memory_available,
                expected.system_memory_available);
      EXPECT_EQ(actual.system_memory_total, expected.system_memory_total);
      EXPECT_EQ(actual.cobalt_memory_usage, expected.cobalt_memory_usage);
      EXPECT_EQ(actual.cobalt_memory_limit, expected.cobalt_memory_limit);
      EXPECT_STREQ(actual.reason, expected.reason);
    };

    SbLowMemoryKillDetails details = kSentinelDetails;
    EXPECT_EQ(extension_api->GetLowMemoryKillDetails(&details),
              was_low_memory_killed);
    if (!was_low_memory_killed) {
      expect_details_eq(kSentinelDetails, details);
    } else {
      EXPECT_GE(details.timestamp_posix_usec, 0);
      EXPECT_GE(details.foreground_status,
                kSbLowMemoryKillForegroundStatusUnknown);
      EXPECT_LE(details.foreground_status,
                kSbLowMemoryKillForegroundStatusBackground);
      EXPECT_GE(details.pressure_source, kSbLowMemoryKillPressureSourceUnknown);
      EXPECT_LE(details.pressure_source, kSbLowMemoryKillPressureSourceCobalt);
      EXPECT_GE(details.system_memory_available, -1);
      EXPECT_GE(details.system_memory_total, -1);
      EXPECT_GE(details.cobalt_memory_usage, -1);
      EXPECT_GE(details.cobalt_memory_limit, -1);
      EXPECT_LT(strnlen(details.reason, sizeof(details.reason)),
                sizeof(details.reason))
          << "SbLowMemoryKillDetails::reason must be null-terminated";

      SbLowMemoryKillDetails second_details = kSentinelDetails;
      EXPECT_TRUE(extension_api->GetLowMemoryKillDetails(&second_details));
      expect_details_eq(details, second_details);
    }
  }

  const ExtensionApi* second_extension_api =
      static_cast<const ExtensionApi*>(SbSystemGetExtension(kExtensionName));
  EXPECT_EQ(second_extension_api, extension_api)
      << "Extension struct should be a singleton";
}

}  // namespace starboard
