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

// Starboard Crashpad wrapper for the Option A prototype, built when
// `use_crashpad_option_a = true`. Uses MinimalCrashpadClient with zero
// //base, //copied_base, or //third_party/crashpad dependencies.

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <map>
#include <string>
#include <vector>

#include "build/build_config.h"
#include "starboard/common/log.h"
#include "starboard/common/system_property.h"
#include "starboard/configuration_constants.h"
#include "starboard/crashpad_wrapper/minimal_client.h"
#include "starboard/crashpad_wrapper/wrapper.h"
#include "starboard/extension/crashpad_launcher.h"
#include "starboard/extension/loader_app_metrics.h"
#include "starboard/system.h"

using starboard::kSystemPropertyMaxLength;

namespace crashpad {

const char kCrashpadVersionKey[] = "ver";
const char kCrashpadProductKey[] = "prod";
const char kCrashpadCertScopeKey[] = "cert_scope";

namespace {

const std::string kCrashpadVersion = "1.0.0.0";
#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
const std::string kUploadUrl("https://clients2.google.com/cr/report");
#else
const std::string kUploadUrl("https://clients2.google.com/cr/staging_report");
#endif

std::string DirName(const std::string& path) {
  size_t pos = path.find_last_of(kSbFileSepChar);
  if (pos == std::string::npos) {
    return ".";
  }
  return path.substr(0, pos);
}

std::string GetPathToTrampolineBinary() {
  std::vector<char> exe_path(kSbFileMaxPath);
  if (!SbSystemGetPath(kSbSystemPathExecutableFile, exe_path.data(),
                       kSbFileMaxPath)) {
    SB_LOG(ERROR) << "Couldn't retrieve path to executable.";
    return "";
  }
  std::string dir = DirName(exe_path.data());
  dir.push_back(kSbFileSepChar);
  dir.append("crashpad_handler_trampoline");
  return dir;
}

std::string GetPathToHandlerLibrary() {
  std::vector<char> exe_path(kSbFileMaxPath);
  if (!SbSystemGetPath(kSbSystemPathExecutableFile, exe_path.data(),
                       kSbFileMaxPath)) {
    SB_LOG(ERROR) << "Couldn't retrieve path to executable.";
    return "";
  }
  // Always load the handler from slot 0 (system image), never from an
  // Evergreen update slot, so a broken update cannot break crash reporting.
  std::string dir = DirName(exe_path.data());
  dir.push_back(kSbFileSepChar);
  dir.append("libcrashpad_handler.so");
  return dir;
}

std::string GetDatabasePathString() {
  std::vector<char> cache_directory_path(kSbFileMaxPath);
  if (!SbSystemGetPath(kSbSystemPathCacheDirectory, cache_directory_path.data(),
                       kSbFileMaxPath)) {
    SB_LOG(ERROR) << "Couldn't retrieve path to database directory";
    return "";
  }

  std::string crashpad_directory_path(cache_directory_path.data());
  crashpad_directory_path.push_back(kSbFileSepChar);
  crashpad_directory_path.append("crashpad_database");
  struct stat info;
  if (mkdir(crashpad_directory_path.c_str(), 0700) != 0 &&
      !(stat(crashpad_directory_path.c_str(), &info) == 0 &&
        S_ISDIR(info.st_mode))) {
    SB_LOG(ERROR) << "Couldn't create directory for crashpad database";
    return "";
  }

  return crashpad_directory_path;
}

std::string GetProductName() {
#if BUILDFLAG(IS_STARBOARD)
  return "Cobalt_Evergreen";
#else
  return "Cobalt";
#endif
}

std::map<std::string, std::string> GetPlatformInfo() {
  std::map<std::string, std::string> platform_info;

  char sb_ver[64];
  snprintf(sb_ver, sizeof(sb_ver), "Starboard/%d", SB_API_VERSION);
  platform_info.insert({"starboard_version", sb_ver});

  std::vector<char> value(kSystemPropertyMaxLength);
  if (SbSystemGetProperty(kSbSystemPropertySystemIntegratorName, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"system_integrator_name", value.data()});
  }

#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  platform_info.insert({"build_configuration", "gold"});
#elif defined(OFFICIAL_BUILD)
  platform_info.insert({"build_configuration", "qa"});
#elif defined(NDEBUG)
  platform_info.insert({"build_configuration", "devel"});
#else
  platform_info.insert({"build_configuration", "debug"});
#endif

  if (SbSystemGetProperty(kSbSystemPropertyUserAgentAuxField, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"aux_field", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyChipsetModelNumber, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"chipset_model_number", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyModelYear, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"model_year", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyFirmwareVersion, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"firmware_version", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyBrandName, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"brand", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyModelName, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({"model", value.data()});
  }
  if (SbSystemGetProperty(kSbSystemPropertyCertificationScope, value.data(),
                          kSystemPropertyMaxLength)) {
    platform_info.insert({kCrashpadCertScopeKey, value.data()});
  }

  return platform_info;
}

void RecordStatus(CrashpadInstallationStatus status) {
  auto metrics_extension =
      static_cast<const StarboardExtensionLoaderAppMetricsApi*>(
          SbSystemGetExtension(kStarboardExtensionLoaderAppMetricsName));
  if (metrics_extension &&
      strcmp(metrics_extension->name,
             kStarboardExtensionLoaderAppMetricsName) == 0 &&
      metrics_extension->version >= 1) {
    metrics_extension->SetCrashpadInstallationStatus(status);
  }
}

void LauncherDumpWithoutCrashing(void* ucontext) {
  MinimalCrashpadClient::Get()->DumpWithoutCrashing(ucontext);
}

bool LauncherGetDatabasePath(char* out_path, size_t max_length) {
  const std::string& path = MinimalCrashpadClient::Get()->database_path();
  if (path.empty() || path.size() + 1 > max_length) {
    return false;
  }
  memcpy(out_path, path.c_str(), path.size() + 1);
  return true;
}

bool LauncherGetHandlerPath(char* out_path, size_t max_length) {
  const std::string& path = MinimalCrashpadClient::Get()->handler_path();
  if (path.empty() || path.size() + 1 > max_length) {
    return false;
  }
  memcpy(out_path, path.c_str(), path.size() + 1);
  return true;
}

}  // namespace

#if !defined(OS_ANDROID)
void InstallCrashpadHandler(const std::string& ca_certificates_path) {
  InstallCrashpadHandlerImpl(ca_certificates_path);
}
#endif  // !defined(OS_ANDROID)

void InstallCrashpadHandlerImpl(const std::string& ca_certificates_path) {
  const std::string trampoline_path = GetPathToTrampolineBinary();
  const std::string handler_path = GetPathToHandlerLibrary();

  struct stat file_info;
  if (trampoline_path.empty() ||
      stat(trampoline_path.c_str(), &file_info) != 0) {
    SB_LOG(ERROR) << "crashpad_handler_trampoline not at expected location of "
                  << trampoline_path;
    RecordStatus(
        CrashpadInstallationStatus::kFailedCrashpadHandlerBinaryNotFound);
    return;
  }
  if (handler_path.empty() || stat(handler_path.c_str(), &file_info) != 0) {
    SB_LOG(ERROR) << "libcrashpad_handler.so not at expected location of "
                  << handler_path;
    RecordStatus(
        CrashpadInstallationStatus::kFailedCrashpadHandlerBinaryNotFound);
    return;
  }

  const std::string database_path = GetDatabasePathString();
  if (database_path.empty()) {
    RecordStatus(
        CrashpadInstallationStatus::kFailedDatabaseInitializationFailed);
    return;
  }

  std::map<std::string, std::string> default_annotations = {
      {kCrashpadVersionKey, kCrashpadVersion},
      {kCrashpadProductKey, GetProductName()},
  };
  const std::map<std::string, std::string> platform_info = GetPlatformInfo();
  default_annotations.insert(platform_info.begin(), platform_info.end());

  if (!MinimalCrashpadClient::Get()->Install(
          trampoline_path, handler_path, database_path, ca_certificates_path,
          kUploadUrl, default_annotations)) {
    SB_LOG(ERROR) << "Failed to install the minimal Crashpad signal handler";
    RecordStatus(
        CrashpadInstallationStatus::kFailedSignalHandlerInstallationFailed);
    return;
  }

  auto launcher_extension =
      static_cast<const CobaltExtensionCrashpadLauncherApi*>(
          SbSystemGetExtension(kCobaltExtensionCrashpadLauncherName));
  if (launcher_extension && launcher_extension->version >= 1 &&
      launcher_extension->RegisterCallbacks) {
    launcher_extension->RegisterCallbacks(&LauncherDumpWithoutCrashing,
                                          &LauncherGetDatabasePath,
                                          &LauncherGetHandlerPath);
  }

  RecordStatus(CrashpadInstallationStatus::kSucceeded);
}

bool AddEvergreenInfoToCrashpad(EvergreenInfo evergreen_info) {
  return MinimalCrashpadClient::Get()->SetEvergreenInfo(evergreen_info);
}

bool InsertCrashpadAnnotation(const char* key, const char* value) {
  // With Option A, Cobalt owns runtime annotations via CrashpadInfo in
  // libcobalt; Starboard does not maintain dynamic annotations.
  (void)key;
  (void)value;
  return false;
}

void DumpWithoutCrashingWrapper() {
  // Cobalt calls CrashpadLauncher::DumpWithoutCrashing(ucontext) directly.
}

int ReadReports(SbNativeStabilityReport* reports, int max_num_reports) {
  // With Option A, Cobalt owns database access and ReadReports.
  (void)reports;
  (void)max_num_reports;
  return -1;
}

}  // namespace crashpad
