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

// Minimal Starboard-level trampoline for the modular Crashpad handler.
// Built without //base or //copied_base. Loads libcrashpad_handler.so via
// ElfLoader against the restricted POSIX-only handler interface (no JVM, no
// Starboard UI/media APIs, plus ptrace/waitpid) and invokes
// CrashpadHandlerMain(argc - 1, argv + 1).

#include <stdio.h>
#include <stdlib.h>

#include <memory>

#include "starboard/elf_loader/elf_loader.h"
#include "starboard/elf_loader/exported_symbols.h"

int main(int argc, char* argv[]) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <handler_so_path> [crashpad_handler_args...]\n",
            argv[0]);
    return EXIT_FAILURE;
  }

  elf_loader::ElfLoader loader;
  if (!loader.LoadRestricted(
          argv[1], elf_loader::ExportedSymbols::CreateForCrashpadHandler())) {
    fprintf(stderr, "crashpad_handler_trampoline: failed to load '%s'\n",
            argv[1]);
    return EXIT_FAILURE;
  }

  using CrashpadHandlerMainFn = int (*)(int, char*[]);
  auto handler_main = reinterpret_cast<CrashpadHandlerMainFn>(
      loader.LookupSymbol("CrashpadHandlerMain"));
  if (!handler_main) {
    fprintf(stderr,
            "crashpad_handler_trampoline: failed to find CrashpadHandlerMain "
            "in '%s'\n",
            argv[1]);
    return EXIT_FAILURE;
  }

  return handler_main(argc - 1, argv + 1);
}
