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

// Standalone helper executable used by SuspendSignalsFreezeRaceTest to exercise
// real POSIX signals (SIGTSTP, SIGCONT, SIGPWR), InstallSuspendSignalHandlers()
// / SignalHandlTh, and real FreezeDone() -> raise(SIGSTOP) in an isolated child
// process without interfering with the parent GTest runner.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <optional>
#include <string>
#include <thread>

#include "starboard/event.h"
#include "starboard/shared/signal/crash_signals.h"
#include "starboard/shared/signal/suspend_signals.h"
#include "starboard/shared/starboard/queue_application.h"

namespace {

struct HelperConfig {
  std::string mode = "normal";
  int status_fd = -1;
  int release_fd = -1;
  bool install_crash_signals = false;
  bool blocked_once = false;
};

HelperConfig g_config;

void WriteByte(int fd, char value) {
  if (fd < 0) {
    return;
  }
  while (true) {
    const ssize_t rc = ::write(fd, &value, 1);
    if (rc == 1) {
      return;
    }
    if (rc < 0 && errno == EINTR) {
      continue;
    }
    return;
  }
}

bool ReadByte(int fd, char* out) {
  if (fd < 0) {
    return false;
  }
  while (true) {
    const ssize_t rc = ::read(fd, out, 1);
    if (rc == 1) {
      return true;
    }
    if (rc < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
}

void OnSbEvent(const SbEvent* event) {
  switch (event->type) {
    case kSbEventTypeStart:
      WriteByte(g_config.status_fd, 'S');
      break;
    case kSbEventTypeBlur:
      WriteByte(g_config.status_fd, 'b');
      break;
    case kSbEventTypeConceal:
      WriteByte(g_config.status_fd, 'c');
      if (g_config.mode == "block_on_conceal" && !g_config.blocked_once) {
        g_config.blocked_once = true;
        WriteByte(g_config.status_fd, 'B');
        char release = 0;
        ReadByte(g_config.release_fd, &release);
      }
      break;
    case kSbEventTypeFreeze:
      if (g_config.mode == "block_on_freeze" && !g_config.blocked_once) {
        g_config.blocked_once = true;
        WriteByte(g_config.status_fd, 'B');
        char release = 0;
        ReadByte(g_config.release_fd, &release);
      }
      WriteByte(g_config.status_fd, 'f');
      break;
    case kSbEventTypeFocus:
      WriteByte(g_config.status_fd, 'F');
      break;
    case kSbEventTypeStop:
      WriteByte(g_config.status_fd, 'X');
      break;
    default:
      break;
  }
}

class HelperQueueApplication : public starboard::QueueApplication {
 public:
  HelperQueueApplication(SbEventHandleCallback callback,
                         bool start_immediate,
                         bool emit_dispatch_done)
      : starboard::QueueApplication(callback),
        start_immediate_(start_immediate),
        emit_dispatch_done_(emit_dispatch_done) {}

 protected:
  void Initialize() override {
    if (!start_immediate_) {
      WriteByte(g_config.status_fd, 'U');
    }
  }

  bool IsStartImmediate() override { return start_immediate_; }

  bool MayHaveSystemEvents() override { return false; }

  Event* WaitForSystemEventWithTimeout(int64_t /*time*/) override {
    return nullptr;
  }

  void WakeSystemEventWait() override {}

  void Inject(Event* event) override {
    // Capture the event type before handing ownership to the queue so the main
    // thread cannot delete it before we inspect it.
    const std::optional<SbEventType> type =
        (event && event->event) ? std::optional<SbEventType>(event->event->type)
                                : std::nullopt;
    starboard::QueueApplication::Inject(event);
    if (!type.has_value()) {
      return;
    }
    // write() is POSIX async-signal-safe, so reporting enqueue from
    // SignalHandlTh lets the parent synchronize deterministically without
    // sleeps.
    if (*type == kSbEventTypeFocus) {
      WriteByte(g_config.status_fd, 'q');
    } else if (*type == kSbEventTypeStop) {
      if (g_config.mode == "verify_stop_thread") {
        char thread_name[32] = {};
        if (::pthread_getname_np(::pthread_self(), thread_name,
                                 sizeof(thread_name)) == 0 &&
            strcmp(thread_name, "SignalHandlTh") == 0) {
          WriteByte(g_config.status_fd, 't');
        } else {
          WriteByte(g_config.status_fd, 'w');
        }
      }
      WriteByte(g_config.status_fd, 'p');
    } else if (*type == kSbEventTypeFreeze) {
      WriteByte(g_config.status_fd, 'z');
    }
  }

  bool DispatchNextEvent() override {
    const bool keep_running = starboard::QueueApplication::DispatchNextEvent();
    if (emit_dispatch_done_) {
      WriteByte(g_config.status_fd, 'd');
    }
    return keep_running;
  }

 private:
  const bool start_immediate_;
  const bool emit_dispatch_done_;
};

bool ParseArgValue(const char* arg, const char* prefix, std::string* out) {
  const size_t prefix_len = strlen(prefix);
  if (strncmp(arg, prefix, prefix_len) != 0) {
    return false;
  }
  *out = arg + prefix_len;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    std::string value;
    if (ParseArgValue(argv[i], "--mode=", &value)) {
      g_config.mode = value;
    } else if (ParseArgValue(argv[i], "--status-fd=", &value)) {
      g_config.status_fd = atoi(value.c_str());
    } else if (ParseArgValue(argv[i], "--release-fd=", &value)) {
      g_config.release_fd = atoi(value.c_str());
    } else if (strcmp(argv[i], "--install-crash-signals") == 0) {
      g_config.install_crash_signals = true;
    }
  }

  if (g_config.install_crash_signals) {
    starboard::InstallCrashSignalHandlers();
  }
  starboard::InstallSuspendSignalHandlers();

  if (g_config.mode == "verify_stop_thread") {
    auto all_stop_signals_blocked = []() {
      sigset_t mask;
      ::sigemptyset(&mask);
      if (::pthread_sigmask(SIG_SETMASK, nullptr, &mask) != 0) {
        return false;
      }
      return ::sigismember(&mask, SIGHUP) == 1 &&
             ::sigismember(&mask, SIGINT) == 1 &&
             ::sigismember(&mask, SIGTERM) == 1;
    };
    bool worker_blocked = false;
    std::thread worker([&]() { worker_blocked = all_stop_signals_blocked(); });
    worker.join();
    WriteByte(g_config.status_fd,
              (all_stop_signals_blocked() && worker_blocked) ? 'M' : 'E');
  }

  const bool start_immediate = (g_config.mode != "unstarted");
  const bool emit_dispatch_done = (g_config.mode == "unstarted");

  // Keep |app| alive until UninstallSuspendSignalHandlers() joins SignalHandlTh
  // (matching SbRunStarboardMain's teardown order in run_starboard_main.cc).
  HelperQueueApplication app(&OnSbEvent, start_immediate, emit_dispatch_done);
  const int result = app.Run(argc, argv);

  starboard::UninstallSuspendSignalHandlers();
  if (g_config.install_crash_signals) {
    starboard::UninstallCrashSignalHandlers();
  }
  return result;
}
