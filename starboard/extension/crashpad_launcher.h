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

#ifndef STARBOARD_EXTENSION_CRASHPAD_LAUNCHER_H_
#define STARBOARD_EXTENSION_CRASHPAD_LAUNCHER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define kCobaltExtensionCrashpadLauncherName \
  "dev.cobalt.extension.CrashpadLauncher"

typedef void (*CrashpadDumpWithoutCrashingCallback)(void* ucontext);
typedef bool (*CrashpadGetPathCallback)(char* out_path, size_t max_length);

// Extension exposed by Starboard implementations using the minimal
// Starboard-level Crashpad client (Option A prototype).
// Presence of this extension tells Cobalt to own annotations (via
// CrashpadInfo), database initialization, and ReadReports in libcobalt, while
// delegating handler launch / DumpWithoutCrashing to Starboard.
typedef struct CobaltExtensionCrashpadLauncherApi {
  // Name should be the string |kCobaltExtensionCrashpadLauncherName|.
  const char* name;

  // This specifies the version of the API that is implemented.
  uint32_t version;

  // The fields below this point were added in version 1 or later.

  // Triggers a non-crashing dump using the provided |ucontext| (ucontext_t*)
  // captured by Cobalt. If |ucontext| is NULL, Starboard may capture a
  // fallback context or skip.
  void (*DumpWithoutCrashing)(void* ucontext);

  // Writes the null-terminated path to the Crashpad database directory into
  // |out_path| (up to |max_length| bytes including NUL). Returns true on
  // success.
  bool (*GetDatabasePath)(char* out_path, size_t max_length);

  // Writes the null-terminated path to the Crashpad handler binary/library into
  // |out_path| (up to |max_length| bytes including NUL). Returns true on
  // success.
  bool (*GetHandlerPath)(char* out_path, size_t max_length);

  // Registers the implementation callbacks from the Starboard Crashpad wrapper.
  void (*RegisterCallbacks)(
      CrashpadDumpWithoutCrashingCallback dump_without_crashing,
      CrashpadGetPathCallback get_database_path,
      CrashpadGetPathCallback get_handler_path);
} CobaltExtensionCrashpadLauncherApi;

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // STARBOARD_EXTENSION_CRASHPAD_LAUNCHER_H_
