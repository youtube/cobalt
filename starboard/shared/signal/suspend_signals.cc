// Copyright 2016 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/shared/signal/suspend_signals.h"

#include <signal.h>
#include <sys/socket.h>

#include <limits>

#include "starboard/common/log.h"
#include "starboard/common/thread.h"
#include "starboard/configuration.h"
#include "starboard/shared/signal/signal_internal.h"
#include "starboard/shared/starboard/application.h"
#include "starboard/system.h"

#if BUILDFLAG(IS_STARBOARD)
#include "starboard/loader_app/pending_restart.h"  // nogncheck
#endif

namespace starboard {

namespace {

const std::initializer_list<int> kAllSignals = {SIGUSR1, SIGUSR2, SIGCONT,
                                                SIGTSTP, SIGPWR,  SIGWINCH};
const std::initializer_list<int> kStopSignals = {SIGHUP, SIGINT, SIGTERM};

int SignalMask(std::initializer_list<int> signal_ids, int action) {
  sigset_t mask;
  ::sigemptyset(&mask);
  for (auto signal_id : signal_ids) {
    ::sigaddset(&mask, signal_id);
  }

  sigset_t previous_mask;
  return ::sigprocmask(action, &mask, &previous_mask);
}

void SetSignalHandler(int signal_id, SignalHandlerFunction handler) {
  struct sigaction action = {};

  action.sa_handler = handler;
  action.sa_flags = 0;
  ::sigemptyset(&action.sa_mask);
  // Atomically block all suspend and stop signals on handler entry (and restore
  // the mask on sigreturn) so signals like SIGCONT, SIGPWR, or SIGTERM cannot
  // nest inside suspend handlers and invert queue order or self-deadlock on
  // Application::lifecycle_inject_mutex_.
  if (handler != SIG_DFL && handler != SIG_IGN) {
    for (auto masked_signal : kAllSignals) {
      ::sigaddset(&action.sa_mask, masked_signal);
    }
    for (auto masked_signal : kStopSignals) {
      ::sigaddset(&action.sa_mask, masked_signal);
    }
  }

  ::sigaction(signal_id, &action, nullptr);
}

void Conceal(int signal_id) {
  LogSignalCaught(signal_id);
  if (Application::GetIfExists()) {
    SbSystemRequestConceal();
  }
}

void Blur(int signal_id) {
  LogSignalCaught(signal_id);
  if (auto* app = Application::GetIfExists()) {
    app->Blur(nullptr, nullptr);
  }
}

void Focus(int signal_id) {
  auto* app = Application::GetIfExists();
  Application::ScopedWakeOrStopSignal guard(app);
  LogSignalCaught(signal_id);
  // TODO: Unfreeze or Focus based on state before frozen?
  guard.Focus(nullptr, nullptr);
}

void Freeze(int signal_id) {
  LogSignalCaught(signal_id);
  if (Application::GetIfExists()) {
    SbSystemRequestFreeze();
  }
}

void Stop(int signal_id) {
  auto* app = Application::GetIfExists();
  Application::ScopedWakeOrStopSignal guard(app);
  LogSignalCaught(signal_id);
  guard.Stop(0);
}

void LowMemory(int signal_id) {
  LogSignalCaught(signal_id);
  if (auto* app = Application::GetIfExists()) {
    app->InjectLowMemoryEvent();
  }
}

#if !defined(MSG_NOSIGNAL)
void Ignore(int signal_id) {
  LogSignalCaught(signal_id);
  SbLogRawDumpStack(1);
  SbLogFlush();
}
#endif

}  // namespace

#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
// See "#if !defined(MSG_NOSIGNAL)" below.
// OS X, which we do not build for today, has another mechanism which
// should be used.
#error On this platform, please use SO_NOSIGPIPE and leave the SIGPIPE \
       handler at default.
#endif

class SignalHandlerThread : public ::starboard::Thread {
 public:
  SignalHandlerThread() : Thread("SignalHandlTh") {}

  void Run() override {
    // Keep process-wide stop signals off SignalHandlTh so they cannot nest with
    // suspend handlers in either direction and self-deadlock on
    // Application::lifecycle_inject_mutex_.
    SignalMask(kStopSignals, SIG_BLOCK);
    SignalMask(kAllSignals, SIG_UNBLOCK);
    while (!WaitForJoin(std::numeric_limits<int64_t>::max())) {
    }
  }
};

void ConfigureSignalHandlerThread(bool start) {
  static SignalHandlerThread handlerThread;
  if (start) {
    handlerThread.Start();
  } else {
    handlerThread.Join();
  }
}

void InstallSuspendSignalHandlers() {
#if !defined(MSG_NOSIGNAL)
  // By default in POSIX, sending to a closed socket causes a SIGPIPE
  // If we cannot disable that behavior, we must ignore SIGPIPE.
  // Ignoring SIGPIPE means cases that use pipes to redirect the stdio
  // log messages may behave in surprising ways, so it's not desirable.
  SetSignalHandler(SIGPIPE, &Ignore);
#endif
  // Signal handlers are guaranteed to run on dedicated thread by
  // blocking them first on the main thread calling this function early.
  // Future created threads inherit the same block mask as per POSIX rules
  // http://pubs.opengroup.org/onlinepubs/009695399/functions/xsh_chap02_04.html
  SignalMask(kAllSignals, SIG_BLOCK);

  SetSignalHandler(SIGUSR1, &Conceal);
  SetSignalHandler(SIGWINCH, &Blur);
  SetSignalHandler(SIGUSR2, &LowMemory);
  SetSignalHandler(SIGCONT, &Focus);
  SetSignalHandler(SIGTSTP, &Freeze);
  SetSignalHandler(SIGPWR, &Stop);
  ConfigureSignalHandlerThread(true);
}

void UninstallSuspendSignalHandlers() {
#if !defined(MSG_NOSIGNAL)
  SetSignalHandler(SIGPIPE, SIG_DFL);
#endif
  SetSignalHandler(SIGUSR1, SIG_DFL);
  SetSignalHandler(SIGWINCH, SIG_DFL);
  SetSignalHandler(SIGUSR2, SIG_DFL);
  SetSignalHandler(SIGCONT, SIG_DFL);
  SetSignalHandler(SIGTSTP, SIG_DFL);
  SetSignalHandler(SIGPWR, SIG_DFL);
  ConfigureSignalHandlerThread(false);
}

}  // namespace starboard
