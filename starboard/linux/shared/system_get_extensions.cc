// Copyright 2020 The Cobalt Authors. All Rights Reserved.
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
#include "starboard/common/string.h"
#include "starboard/extension/configuration.h"
#include "starboard/extension/free_space.h"
#include "starboard/extension/ifa.h"
#include "starboard/extension/low_memory_kill.h"
#include "starboard/extension/memory_mapped_file.h"
#include "starboard/linux/shared/configuration.h"
#include "starboard/linux/shared/ifa.h"
#include "starboard/linux/shared/low_memory_kill.h"
#include "starboard/shared/posix/free_space.h"
#include "starboard/shared/posix/memory_mapped_file.h"

#if BUILDFLAG(IS_STARBOARD)
#include "starboard/elf_loader/evergreen_config.h"
#include "starboard/extension/loader_app_metrics.h"
#include "starboard/shared/starboard/loader_app_metrics.h"
#endif

#if BUILDFLAG(USE_EVERGREEN)
#include "starboard/extension/crash_handler.h"
#include "starboard/extension/native_stability.h"
#include "starboard/extension/platform_service.h"
#include "starboard/linux/shared/platform_service.h"
#include "starboard/shared/starboard/crash_handler.h"
#include "starboard/shared/starboard/native_stability.h"
#if defined(COBALT_USE_CRASHPAD_OPTION_A)
#include "starboard/extension/crashpad_launcher.h"
#include "starboard/shared/starboard/crashpad_launcher.h"
#endif  // defined(COBALT_USE_CRASHPAD_OPTION_A)
#endif  // BUILDFLAG(USE_EVERGREEN)

const void* SbSystemGetExtension(const char* name) {
#if BUILDFLAG(IS_STARBOARD)
  const elf_loader::EvergreenConfig* evergreen_config =
      elf_loader::EvergreenConfig::GetInstance();
  if (evergreen_config != NULL &&
      evergreen_config->custom_get_extension_ != NULL) {
    const void* ext = evergreen_config->custom_get_extension_(name);
    if (ext != NULL) {
      return ext;
    }
  }
#endif
  if (strcmp(name, kCobaltExtensionConfigurationName) == 0) {
    return starboard::GetConfigurationApiLinux();
  }
#if BUILDFLAG(USE_EVERGREEN)
  if (strcmp(name, kCobaltExtensionCrashHandlerName) == 0) {
    return starboard::GetCrashHandlerApi();
  }
#if defined(COBALT_USE_CRASHPAD_OPTION_A)
  if (strcmp(name, kCobaltExtensionCrashpadLauncherName) == 0) {
    return starboard::GetCrashpadLauncherApi();
  }
#endif  // defined(COBALT_USE_CRASHPAD_OPTION_A)
  if (strcmp(name, kStarboardExtensionNativeStabilityName) == 0) {
    return starboard::GetNativeStabilityApi();
  }

  // TODO: b/371419798 - enable for non-evergreen builds once we've resolved the
  // SIGILL in h5vcc_platform_service::H5vccPlatformServiceManagerImpl::Has().
  if (strcmp(name, kCobaltExtensionPlatformServiceName) == 0) {
    return starboard::GetPlatformServiceApiLinux();
  }
#endif  // BUILDFLAG(USE_EVERGREEN)
  if (strcmp(name, kCobaltExtensionMemoryMappedFileName) == 0) {
    return starboard::GetMemoryMappedFileApi();
  }
  if (strcmp(name, kCobaltExtensionFreeSpaceName) == 0) {
    return starboard::GetFreeSpaceApi();
  }
#if BUILDFLAG(IS_STARBOARD)
  if (strcmp(name, kStarboardExtensionLoaderAppMetricsName) == 0) {
    return starboard::GetLoaderAppMetricsApi();
  }
#endif
  if (strcmp(name, kStarboardExtensionLowMemoryKillName) == 0) {
    return starboard::GetLowMemoryKillApi();
  }
  return NULL;
}
