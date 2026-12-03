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

// The loader of non-Evergreen modular builds. On Linux, it is the
// `<module>_loader` executable (starboard/linux/x64x11/starboard_loader.cc).
// On Android, the process is the app, so it lives in the Starboard library,
// and the glue in main_activity.cc runs its main().

#include <dlfcn.h>

#include <string>

#include "starboard/common/command_line.h"
#include "starboard/common/log.h"
#include "starboard/event.h"

namespace {

// The file name of the library of the module to run, e.g. libcobalt.so.
constexpr char kModuleLibrarySwitch[] = "module_library";

std::string g_library;
SbEventHandleCallback g_module_event_handle = nullptr;

void LoadModule() {
  void* handle = dlopen(g_library.c_str(), RTLD_NOW);
  SB_CHECK(handle) << "Failed to load " << g_library << ": " << dlerror();

  // The lookup falls back to the module's dependencies, so a module without
  // SbEventHandle would get this library's weak, empty one.
  void* event_handle = dlsym(handle, "SbEventHandle");
  SB_CHECK(event_handle &&
           event_handle != reinterpret_cast<void*>(&SbEventHandle))
      << g_library << " has no SbEventHandle";

  g_module_event_handle = reinterpret_cast<SbEventHandleCallback>(event_handle);
  SB_LOG(INFO) << "Loaded " << g_library;
}

void HandleEvent(const SbEvent* event) {
  // The module's static initializers call into Starboard, which is ready
  // once the application dispatches its first event, so load it then.
  if (!g_module_event_handle) {
    LoadModule();
  }

  g_module_event_handle(event);
}

}  // namespace

int main(int argc, char** argv) {
  const starboard::CommandLine command_line(argc, argv);

  g_library = command_line.GetSwitchValue(kModuleLibrarySwitch);
  SB_CHECK(!g_library.empty())
      << "No module library given with --" << kModuleLibrarySwitch;

  return SbRunStarboardMain(argc, argv, &HandleEvent);
}
