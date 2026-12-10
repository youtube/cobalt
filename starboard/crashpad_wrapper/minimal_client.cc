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

#include "starboard/crashpad_wrapper/minimal_client.h"

#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <vector>

#include "starboard/common/log.h"

#ifndef PR_SET_PTRACER
#define PR_SET_PTRACER 0x59616d61
#endif

namespace crashpad {

namespace {

// Client/handler protocol structs matching:
//   - third_party/crashpad/crashpad/util/linux/exception_information.h
//   -
//   third_party/crashpad/crashpad/snapshot/sanitized/sanitization_information.h
// Redeclared here so Starboard has zero //third_party/crashpad or //base deps.
#pragma pack(push, 1)
struct MinimalExceptionInformation {
  uint64_t siginfo_address;
  uint64_t context_address;
  pid_t thread_id;
};

struct MinimalSanitizationInformation {
  uint64_t allowed_annotations_address;
  uint64_t target_module_address;
  uint64_t allowed_memory_ranges_address;
  uint8_t sanitize_stacks;
};
#pragma pack(pop)

static_assert(sizeof(MinimalExceptionInformation) == 20,
              "ExceptionInformation layout is part of the handler protocol");
static_assert(sizeof(MinimalSanitizationInformation) == 25,
              "SanitizationInformation layout is part of the handler protocol");

// Matches crashpad::Signals::kSimulatedSigno.
constexpr int kSimulatedSigno = -1;

// Matches crashpad::Signals::IsCrashSignal().
constexpr int kCrashSignals[] = {
    SIGABRT, SIGBUS, SIGFPE,  SIGILL,  SIGQUIT,
    SIGSEGV, SIGSYS, SIGTRAP, SIGXCPU, SIGXFSZ,
};

constexpr int32_t kDumpNotDone = 0;
constexpr int32_t kDumpDone = 1;

const MinimalSanitizationInformation kSanitizationInfo = {
    /*allowed_annotations_address=*/0,
    /*target_module_address=*/0,
    /*allowed_memory_ranges_address=*/0,
    /*sanitize_stacks=*/1,
};

// Module-level state accessed from the async-signal-safe crash handler.
// g_argv_strings and g_argv are built once in Install() before signal handlers
// are registered and never mutated afterwards.
bool g_installed = false;
std::vector<std::string> g_argv_strings;
std::vector<const char*> g_argv;
MinimalExceptionInformation g_exception_info = {};
EvergreenInfo g_evergreen_info = {};
struct sigaction g_old_actions[NSIG] = {};
int32_t g_dump_done_futex = kDumpNotDone;
std::atomic_flag g_disabled = ATOMIC_FLAG_INIT;

// Serializes concurrent DumpWithoutCrashing() calls. Never acquired in the
// crash signal handler.
std::mutex g_dump_mutex;

std::string FormatPointerArg(const char* name, const void* addr) {
  char buf[128];
  snprintf(buf, sizeof(buf), "--%s=%p", name, addr);
  return std::string(buf);
}

// True if returning from the signal handler re-executes the faulting
// instruction and re-raises the signal autonomously. Mirrors
// crashpad::Signals::WillSignalReraiseAutonomously().
bool WillReraiseAutonomously(const siginfo_t* siginfo) {
  const int sig = siginfo->si_signo;
  return (sig == SIGBUS || sig == SIGFPE || sig == SIGILL || sig == SIGSEGV) &&
         siginfo->si_code > 0;
}

void SignalTrampoline(int signo, siginfo_t* siginfo, void* context) {
  // Async-signal-safe crash handler: launch the trampoline once; secondary
  // crashing threads wait on g_dump_done_futex before re-raising.
  if (!g_disabled.test_and_set()) {
    // Populate exception info and launch the trampoline + handler.
    g_exception_info.siginfo_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(siginfo));
    g_exception_info.context_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(context));
    g_exception_info.thread_id = static_cast<pid_t>(syscall(SYS_gettid));

    const int prev_dumpable = prctl(PR_GET_DUMPABLE, 0, 0, 0, 0);
    if (prev_dumpable == 0) {
      prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
    }
    prctl(PR_SET_PTRACER, getpid(), 0, 0, 0);

    pid_t pid = fork();
    if (pid == 0) {
      execv(g_argv[0], const_cast<char* const*>(g_argv.data()));
      _exit(127);
    } else if (pid > 0) {
      int status = 0;
      while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
      }
    }

    prctl(PR_SET_PTRACER, 0, 0, 0, 0);
    if (prev_dumpable == 0) {
      prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    }

    g_dump_done_futex = kDumpDone;
    syscall(SYS_futex, &g_dump_done_futex, FUTEX_WAKE_PRIVATE, INT_MAX, nullptr,
            nullptr, 0);
  } else {
    struct timespec timeout = {5, 0};
    syscall(SYS_futex, &g_dump_done_futex, FUTEX_WAIT_PRIVATE, kDumpNotDone,
            &timeout, nullptr, 0);
  }

  // Restore previous signal disposition and reraise preserving siginfo.
  if (signo >= 0 && signo < NSIG) {
    if (sigaction(signo, &g_old_actions[signo], nullptr) != 0) {
      signal(signo, SIG_DFL);
    }
  } else {
    signal(signo, SIG_DFL);
  }

  if (siginfo && syscall(SYS_rt_tgsigqueueinfo, getpid(), syscall(SYS_gettid),
                         signo, siginfo) == 0) {
    return;
  }
  if (!siginfo || !WillReraiseAutonomously(siginfo)) {
    raise(signo);
  }
}

}  // namespace

// static
MinimalCrashpadClient* MinimalCrashpadClient::Get() {
  static auto* instance = new MinimalCrashpadClient();
  return instance;
}

MinimalCrashpadClient::MinimalCrashpadClient() = default;

bool MinimalCrashpadClient::Install(
    const std::string& trampoline_path,
    const std::string& handler_path,
    const std::string& database_path,
    const std::string& ca_certificates_path,
    const std::string& url,
    const std::map<std::string, std::string>& annotations) {
  if (g_installed) {
    SB_LOG(ERROR) << "MinimalCrashpadClient already installed";
    return false;
  }

  database_path_ = database_path;
  handler_path_ = handler_path;
  memset(&g_evergreen_info, 0, sizeof(g_evergreen_info));
  memset(&g_exception_info, 0, sizeof(g_exception_info));

  g_argv_strings.clear();
  g_argv_strings.push_back(trampoline_path);
  g_argv_strings.push_back(handler_path);
  g_argv_strings.push_back("--database=" + database_path);
  g_argv_strings.push_back("--url=" + url);
  if (!ca_certificates_path.empty()) {
    g_argv_strings.push_back("--ca-certificates-path=" + ca_certificates_path);
  }
  g_argv_strings.push_back("--no-periodic-tasks");
  g_argv_strings.push_back(
      FormatPointerArg("sanitization-information", &kSanitizationInfo));
  g_argv_strings.push_back(
      FormatPointerArg("trace-parent-with-exception", &g_exception_info));
  // Always pass the stable address of g_evergreen_info; ProcessSnapshotLinux
  // skips it when base_address == 0 (pre-libcobalt crashes), so argv never
  // needs to be mutated after Install().
  g_argv_strings.push_back(
      FormatPointerArg("evergreen-information", &g_evergreen_info));

  for (const auto& kv : annotations) {
    g_argv_strings.push_back("--annotation=" + kv.first + "=" + kv.second);
  }

  g_argv.clear();
  g_argv.reserve(g_argv_strings.size() + 1);
  for (const auto& s : g_argv_strings) {
    g_argv.push_back(s.c_str());
  }
  g_argv.push_back(nullptr);

  InstallSignalStack();
  return InstallSignalHandlers();
}

bool MinimalCrashpadClient::SetEvergreenInfo(const EvergreenInfo& info) {
  g_evergreen_info = info;
  return true;
}

void MinimalCrashpadClient::DumpWithoutCrashing(void* ucontext) {
  if (!g_installed || !ucontext) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_dump_mutex);
  siginfo_t siginfo;
  memset(&siginfo, 0, sizeof(siginfo));
  siginfo.si_signo = kSimulatedSigno;
  LaunchHandlerAndWait(&siginfo, ucontext);
}

void MinimalCrashpadClient::InstallSignalStack() {
  constexpr size_t kStackSize = 64 * 1024;
  void* stack_mem = mmap(nullptr, kStackSize, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (stack_mem == MAP_FAILED) {
    SB_LOG(WARNING) << "mmap for sigaltstack failed";
    return;
  }
  stack_t ss;
  ss.ss_sp = stack_mem;
  ss.ss_size = kStackSize;
  ss.ss_flags = 0;
  if (sigaltstack(&ss, nullptr) != 0) {
    SB_LOG(WARNING) << "sigaltstack failed: " << strerror(errno);
  }
}

bool MinimalCrashpadClient::InstallSignalHandlers() {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = &SignalTrampoline;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);

  for (int signo : kCrashSignals) {
    if (sigaction(signo, &sa, &g_old_actions[signo]) != 0) {
      SB_LOG(ERROR) << "sigaction failed for signal " << signo << ": "
                    << strerror(errno);
      return false;
    }
  }
  g_installed = true;
  return true;
}

void MinimalCrashpadClient::LaunchHandlerAndWait(void* siginfo_ptr,
                                                 void* context) {
  g_exception_info.siginfo_address =
      static_cast<uint64_t>(reinterpret_cast<uintptr_t>(siginfo_ptr));
  g_exception_info.context_address =
      static_cast<uint64_t>(reinterpret_cast<uintptr_t>(context));
  g_exception_info.thread_id = static_cast<pid_t>(syscall(SYS_gettid));

  const int prev_dumpable = prctl(PR_GET_DUMPABLE, 0, 0, 0, 0);
  if (prev_dumpable == 0) {
    prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
  }
  prctl(PR_SET_PTRACER, getpid(), 0, 0, 0);

  pid_t pid = fork();
  if (pid == 0) {
    execv(g_argv[0], const_cast<char* const*>(g_argv.data()));
    _exit(127);
  } else if (pid > 0) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
  }

  prctl(PR_SET_PTRACER, 0, 0, 0, 0);
  if (prev_dumpable == 0) {
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
  }
}

}  // namespace crashpad
