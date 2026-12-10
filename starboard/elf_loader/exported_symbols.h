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

#ifndef STARBOARD_ELF_LOADER_EXPORTED_SYMBOLS_H_
#define STARBOARD_ELF_LOADER_EXPORTED_SYMBOLS_H_

#include <map>
#include <memory>
#include <string>

namespace elf_loader {

// class representing all exported symbols
// by the starboard layer.

// The elf_loader will not use any other symbols
// outside of the set represented in this class.
class ExportedSymbols {
 public:
  ExportedSymbols();

  // Creates a restricted POSIX-only symbol table for loading the modular
  // Crashpad handler without exposing Starboard UI/media/JVM APIs, while
  // adding handler-specific POSIX calls (e.g. ptrace, waitpid).
  static std::unique_ptr<ExportedSymbols> CreateForCrashpadHandler();

  // Returns the address of the symbol |name|. If the symbol is not registered
  // in the Starboard ABI, returns nullptr for weak symbols (or in official
  // builds) and falls back to host dlsym for strong symbols in non-official
  // builds.
  const void* Lookup(const char* name, bool is_weak = false) const;

 private:
  struct CrashpadHandlerTag {};
  explicit ExportedSymbols(CrashpadHandlerTag);

  void RegisterPosixSymbols();

  std::map<std::string, const void*> map_;
  bool allow_dlsym_fallback_ = true;

  ExportedSymbols(const ExportedSymbols&) = delete;
  void operator=(const ExportedSymbols&) = delete;
};

}  // namespace elf_loader
#endif  // STARBOARD_ELF_LOADER_EXPORTED_SYMBOLS_H_
