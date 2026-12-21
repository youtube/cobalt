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

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <initializer_list>

#include "starboard/common/check_op.h"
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

sigset_t BuildSignalSet(std::initializer_list<int> signal_ids) {
  sigset_t mask;
  ::sigemptyset(&mask);
  for (int signal_id : signal_ids) {
    ::sigaddset(&mask, signal_id);
  }
  return mask;
}

sigset_t BuildManagedSignalSet() {
  sigset_t mask = BuildSignalSet(kAllSignals);
  for (int signal_id : kStopSignals) {
    ::sigaddset(&mask, signal_id);
  }
  return mask;
}

// Installed while managed signals are blocked so the kernel never discards
// signals whose default action is ignore (such as SIGCONT or SIGWINCH) before
// signalfd reads them. Callers (such as tests) can still set SIG_IGN to
// suppress delivery.
void NoOpHandler(int /*signal_id*/) {}

void SetSignalHandler(int signal_id, SignalHandlerFunction handler) {
  struct sigaction action = {};
  action.sa_handler = handler;
  action.sa_flags = 0;
  ::sigemptyset(&action.sa_mask);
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

void StopViaSystemRequest(int signal_id) {
  auto* app = Application::GetIfExists();
  Application::ScopedWakeOrStopSignal guard(app);
  LogSignalCaught(signal_id);
  if (app) {
    SbSystemRequestStop(0);
  }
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

void DispatchSignal(int signal_id) {
  switch (signal_id) {
    case SIGUSR1:
      Conceal(signal_id);
      break;
    case SIGWINCH:
      Blur(signal_id);
      break;
    case SIGUSR2:
      LowMemory(signal_id);
      break;
    case SIGCONT:
      Focus(signal_id);
      break;
    case SIGTSTP:
      Freeze(signal_id);
      break;
    case SIGPWR:
      Stop(signal_id);
      break;
    case SIGHUP:
    case SIGINT:
    case SIGTERM:
      StopViaSystemRequest(signal_id);
      break;
    default:
      break;
  }
}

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

  void Start() override {
    sigset_t mask = BuildManagedSignalSet();
    signal_fd_ = ::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    SB_CHECK_GE(signal_fd_, 0);
    stop_event_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    SB_CHECK_GE(stop_event_fd_, 0);
    Thread::Start();
  }

  void Join() override {
    if (stop_event_fd_ >= 0) {
      const uint64_t one = 1;
      while (::write(stop_event_fd_, &one, sizeof(one)) < 0 && errno == EINTR) {
      }
    }
    Thread::Join();
    CloseFds();
  }

  void Run() override {
    // Keep all managed signals blocked on SignalHandlTh and read them
    // synchronously via signalfd so handlers run in normal thread context
    // without async-signal-safety hazards or handler nesting.
    sigset_t mask = BuildManagedSignalSet();
    ::pthread_sigmask(SIG_BLOCK, &mask, nullptr);

    struct pollfd fds[2] = {};
    fds[0].fd = stop_event_fd_;
    fds[0].events = POLLIN;
    fds[1].fd = signal_fd_;
    fds[1].events = POLLIN;

    while (!join_called()) {
      const int rc = ::poll(fds, 2, -1);
      if (rc < 0) {
        if (errno == EINTR) {
          continue;
        }
        SB_LOG(ERROR) << "poll() failed in SignalHandlerThread: " << errno;
        break;
      }
      if (fds[0].revents & POLLIN) {
        break;
      }
      if (fds[1].revents & POLLIN) {
        DrainSignals();
      }
    }
  }

 private:
  void DrainSignals() {
    struct signalfd_siginfo info = {};
    while (!join_called()) {
      const ssize_t bytes_read = ::read(signal_fd_, &info, sizeof(info));
      if (bytes_read == static_cast<ssize_t>(sizeof(info))) {
        DispatchSignal(static_cast<int>(info.ssi_signo));
      } else if (bytes_read < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
  }

  void CloseFds() {
    if (signal_fd_ >= 0) {
      ::close(signal_fd_);
      signal_fd_ = -1;
    }
    if (stop_event_fd_ >= 0) {
      ::close(stop_event_fd_);
      stop_event_fd_ = -1;
    }
  }

  int signal_fd_ = -1;
  int stop_event_fd_ = -1;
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
  // Block managed suspend and stop signals on the main thread before installing
  // dispositions or starting SignalHandlTh. Future threads inherit this block
  // mask per POSIX rules, so these signals are delivered synchronously to
  // SignalHandlTh via signalfd and cannot interrupt arbitrary threads or race
  // with Application teardown after SignalHandlTh is joined.
  sigset_t mask = BuildManagedSignalSet();
  ::pthread_sigmask(SIG_BLOCK, &mask, nullptr);

  for (int signal_id : kAllSignals) {
    SetSignalHandler(signal_id, &NoOpHandler);
  }
  for (int signal_id : kStopSignals) {
    SetSignalHandler(signal_id, &NoOpHandler);
  }
  ConfigureSignalHandlerThread(true);
}

void UninstallSuspendSignalHandlers() {
  ConfigureSignalHandlerThread(false);
#if !defined(MSG_NOSIGNAL)
  SetSignalHandler(SIGPIPE, SIG_DFL);
#endif
  for (int signal_id : kAllSignals) {
    SetSignalHandler(signal_id, SIG_DFL);
  }
  for (int signal_id : kStopSignals) {
    SetSignalHandler(signal_id, SIG_DFL);
  }
  sigset_t stop_mask = BuildSignalSet(kStopSignals);
  ::pthread_sigmask(SIG_UNBLOCK, &stop_mask, nullptr);
}

}  // namespace starboard
