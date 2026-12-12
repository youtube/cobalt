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

// clang-format off
#include "starboard/system.h"
// clang-format on

#include "build/build_config.h"
#include "starboard/android/shared/accessibility_extension.h"
#include "starboard/android/shared/android_media_session_client.h"
#include "starboard/android/shared/configuration.h"
#include "starboard/android/shared/graphics.h"
#include "starboard/android/shared/memory_mapped_file.h"
#include "starboard/android/shared/platform_info.h"
#include "starboard/android/shared/platform_service.h"
#include "starboard/android/shared/player_metrics.h"
#include "starboard/android/shared/player_settings.h"
#include "starboard/android/shared/system_info_api.h"
#include "starboard/common/string.h"
#include "starboard/extension/configuration.h"
#include "starboard/extension/experimental/experimental_features.h"
#include "starboard/extension/experimental/player_metrics.h"
#include "starboard/extension/features.h"
#include "starboard/extension/graphics.h"
#include "starboard/extension/media_session.h"
#include "starboard/extension/memory_mapped_file.h"
#include "starboard/extension/platform_info.h"
#include "starboard/extension/platform_service.h"
#include "starboard/extension/player_settings.h"
#include "starboard/extension/system_info.h"
#include "starboard/shared/starboard/experimental_features.h"
#include "starboard/shared/starboard/features_extension.h"

#if BUILDFLAG(IS_STARBOARD)
#include "starboard/elf_loader/evergreen_config.h"
#include "starboard/extension/loader_app_metrics.h"
#include "starboard/shared/starboard/loader_app_metrics.h"
#if BUILDFLAG(USE_EVERGREEN)
#include "starboard/shared/starboard/crash_handler.h"
#endif
#else  // BUILDFLAG(IS_STARBOARD)
#include "starboard/android/shared/crash_handler.h"
#endif  // BUILDFLAG(IS_STARBOARD)

#if !BUILDFLAG(IS_STARBOARD) || BUILDFLAG(USE_EVERGREEN)
#include "starboard/extension/crash_handler.h"
#include "starboard/extension/native_stability.h"
#include "starboard/shared/starboard/native_stability.h"
#endif  // !BUILDFLAG(IS_STARBOARD) || BUILDFLAG(USE_EVERGREEN)

const void* SbSystemGetExtension(const char* name) {
#if BUILDFLAG(IS_STARBOARD)
  // Extensions the loader app injects into the Evergreen binary, such as the
  // installation manager, take precedence over the platform's own.
  const elf_loader::EvergreenConfig* evergreen_config =
      elf_loader::EvergreenConfig::GetInstance();
  if (evergreen_config != nullptr &&
      evergreen_config->custom_get_extension_ != nullptr) {
    const void* ext = evergreen_config->custom_get_extension_(name);
    if (ext != nullptr) {
      return ext;
    }
  }
#endif
  if (strcmp(name, kCobaltExtensionPlatformServiceName) == 0) {
    return starboard::GetPlatformServiceApiAndroid();
  }
  if (strcmp(name, kCobaltExtensionConfigurationName) == 0) {
    return starboard::GetConfigurationApiAndroid();
  }
  if (strcmp(name, kCobaltExtensionMediaSessionName) == 0) {
    return starboard::GetMediaSessionApi();
  }
  if (strcmp(name, kStarboardExtensionFeaturesName) == 0) {
    return starboard::GetFeaturesApi();
  }
  if (strcmp(name, kCobaltExtensionGraphicsName) == 0) {
    // TODO(b/377052944): Check if this is needed, likely can be
    // deleted.
    // return starboard::GetGraphicsApi();
    return NULL;
  }
#if !BUILDFLAG(IS_STARBOARD) || BUILDFLAG(USE_EVERGREEN)
  if (strcmp(name, kCobaltExtensionCrashHandlerName) == 0) {
    return starboard::GetCrashHandlerApi();
  }
  if (strcmp(name, kStarboardExtensionNativeStabilityName) == 0) {
    return starboard::GetNativeStabilityApi();
  }
#endif  // !BUILDFLAG(IS_STARBOARD) || BUILDFLAG(USE_EVERGREEN)
  if (strcmp(name, kCobaltExtensionPlatformInfoName) == 0) {
    return starboard::GetPlatformInfoApi();
  }
  if (strcmp(name, kStarboardExtensionExperimentalFeaturesConfigurationName) ==
      0) {
    return starboard::GetExperimentalFeaturesConfigurationApi();
  }
  if (strcmp(name, kStarboardExtensionPlayerMetricsName) == 0) {
    return starboard::GetPlayerMetricsApi();
  }
  if (strcmp(name, kStarboardExtensionPlayerSettingsName) == 0) {
    return starboard::GetPlayerSettingsApi();
  }
  if (strcmp(name, kStarboardExtensionAccessibilityName) == 0) {
    return starboard::GetAccessibilityApi();
  }
  if (strcmp(name, kStarboardExtensionSystemInfoName) == 0) {
    return starboard::GetSystemInfoApi();
  }
#if BUILDFLAG(IS_STARBOARD)
  if (strcmp(name, kCobaltExtensionMemoryMappedFileName) == 0) {
    return starboard::GetMemoryMappedFileApi();
  }
  if (strcmp(name, kStarboardExtensionLoaderAppMetricsName) == 0) {
    return starboard::GetLoaderAppMetricsApi();
  }
#endif  // BUILDFLAG(IS_STARBOARD)
  return NULL;
}
