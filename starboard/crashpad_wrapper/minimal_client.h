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

#ifndef STARBOARD_CRASHPAD_WRAPPER_MINIMAL_CLIENT_H_
#define STARBOARD_CRASHPAD_WRAPPER_MINIMAL_CLIENT_H_

#include <map>
#include <string>

#include "starboard/elf_loader/evergreen_info.h"

namespace crashpad {

// Minimal Starboard-level Crashpad client (Option A prototype).
// Implemented in plain C++17 + POSIX with zero dependency on //base,
// //copied_base, or //third_party/crashpad/crashpad/client.
class MinimalCrashpadClient {
 public:
  static MinimalCrashpadClient* Get();

  bool Install(const std::string& trampoline_path,
               const std::string& handler_path,
               const std::string& database_path,
               const std::string& ca_certificates_path,
               const std::string& url,
               const std::map<std::string, std::string>& annotations);

  bool SetEvergreenInfo(const EvergreenInfo& info);

  // Triggers a non-crashing dump using |ucontext| captured by the caller
  // (e.g., crashpad::CaptureContext() in libcobalt). Serialized by a mutex
  // against concurrent DumpWithoutCrashing() calls.
  void DumpWithoutCrashing(void* ucontext);

  const std::string& database_path() const { return database_path_; }
  const std::string& handler_path() const { return handler_path_; }

 private:
  MinimalCrashpadClient();
  ~MinimalCrashpadClient() = delete;

  MinimalCrashpadClient(const MinimalCrashpadClient&) = delete;
  MinimalCrashpadClient& operator=(const MinimalCrashpadClient&) = delete;

  void InstallSignalStack();
  bool InstallSignalHandlers();
  void LaunchHandlerAndWait(void* siginfo_ptr, void* context);

  std::string database_path_;
  std::string handler_path_;
};

}  // namespace crashpad

#endif  // STARBOARD_CRASHPAD_WRAPPER_MINIMAL_CLIENT_H_
