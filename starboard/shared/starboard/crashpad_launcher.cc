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

#include "starboard/shared/starboard/crashpad_launcher.h"

#include <pthread.h>

#include "starboard/common/check_op.h"
#include "starboard/extension/crashpad_launcher.h"

namespace starboard {

namespace {

pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
CrashpadDumpWithoutCrashingCallback g_dump_without_crashing = nullptr;
CrashpadGetPathCallback g_get_database_path = nullptr;
CrashpadGetPathCallback g_get_handler_path = nullptr;

void DumpWithoutCrashing(void* ucontext) {
  SB_CHECK_EQ(pthread_mutex_lock(&g_mutex), 0);
  auto callback = g_dump_without_crashing;
  SB_CHECK_EQ(pthread_mutex_unlock(&g_mutex), 0);
  if (callback) {
    callback(ucontext);
  }
}

bool GetDatabasePath(char* out_path, size_t max_length) {
  SB_CHECK_EQ(pthread_mutex_lock(&g_mutex), 0);
  auto callback = g_get_database_path;
  SB_CHECK_EQ(pthread_mutex_unlock(&g_mutex), 0);
  if (callback) {
    return callback(out_path, max_length);
  }
  return false;
}

bool GetHandlerPath(char* out_path, size_t max_length) {
  SB_CHECK_EQ(pthread_mutex_lock(&g_mutex), 0);
  auto callback = g_get_handler_path;
  SB_CHECK_EQ(pthread_mutex_unlock(&g_mutex), 0);
  if (callback) {
    return callback(out_path, max_length);
  }
  return false;
}

void RegisterCallbacks(
    CrashpadDumpWithoutCrashingCallback dump_without_crashing,
    CrashpadGetPathCallback get_database_path,
    CrashpadGetPathCallback get_handler_path) {
  SB_CHECK_EQ(pthread_mutex_lock(&g_mutex), 0);
  g_dump_without_crashing = dump_without_crashing;
  g_get_database_path = get_database_path;
  g_get_handler_path = get_handler_path;
  SB_CHECK_EQ(pthread_mutex_unlock(&g_mutex), 0);
}

const CobaltExtensionCrashpadLauncherApi kCrashpadLauncherApi = {
    kCobaltExtensionCrashpadLauncherName,
    1,
    &DumpWithoutCrashing,
    &GetDatabasePath,
    &GetHandlerPath,
    &RegisterCallbacks,
};

}  // namespace

const void* GetCrashpadLauncherApi() {
  return &kCrashpadLauncherApi;
}

}  // namespace starboard
