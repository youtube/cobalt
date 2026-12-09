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

// clang-format off
#include "starboard/shared/signal/crash_signals.h"
// clang-format on

#include <signal.h>

#include "starboard/common/log.h"
#include "starboard/configuration.h"
#include "starboard/shared/signal/signal_internal.h"
#include "starboard/shared/starboard/application.h"
#include "starboard/system.h"

namespace starboard {

namespace {

const int kCrashSignalsToTrap[] = {
    SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGSEGV, SIGSYS,
};

const int kStopSignalsToTrap[] = {
    SIGHUP,
    SIGINT,
    SIGTERM,
};

void SetSignalHandler(int signal_id,
                      SignalHandlerFunction handler,
                      bool mask_stop_signals = false) {
  struct sigaction action = {};

  action.sa_handler = handler;
  action.sa_flags = 0;
  ::sigemptyset(&action.sa_mask);
  if (mask_stop_signals) {
    for (int masked_signal : kStopSignalsToTrap) {
      ::sigaddset(&action.sa_mask, masked_signal);
    }
  }

  ::sigaction(signal_id, &action, NULL);
}

void Crash(int signal_id) {
  DumpStackSignalSafe(signal_id);
  UninstallCrashSignalHandlers();
  SbSystemBreakIntoDebugger();
}

void Quit(int signal_id) {
  DumpStackSignalSafe(signal_id);
  SetSignalHandler(SIGQUIT, SIG_DFL);
  ::raise(SIGQUIT);
}

// Note: SIGHUP/SIGINT/SIGTERM stay unblocked on threads other than
// SignalHandlTh to keep ownership separate from suspend_signals.cc. Delivery
// to a thread already holding Application::lifecycle_inject_mutex_ (or
// QueueApplication's event_queue_ mutex) therefore remains a pre-existing
// async-signal-safety hazard.
void Stop(int signal_id) {
  auto* app = Application::GetIfExists();
  Application::ScopedWakeOrStopSignal guard(app);
  LogSignalCaught(signal_id);
  if (app) {
    SbSystemRequestStop(0);
  }
}

}  // namespace

void InstallCrashSignalHandlers() {
  for (int i = 0; i < SB_ARRAY_SIZE_INT(kCrashSignalsToTrap); ++i) {
    SetSignalHandler(kCrashSignalsToTrap[i], &Crash);
  }
  for (int i = 0; i < SB_ARRAY_SIZE_INT(kStopSignalsToTrap); ++i) {
    SetSignalHandler(kStopSignalsToTrap[i], &Stop, /*mask_stop_signals=*/true);
  }
  SetSignalHandler(SIGQUIT, &Quit);
}

void UninstallCrashSignalHandlers() {
  for (int i = 0; i < SB_ARRAY_SIZE_INT(kCrashSignalsToTrap); ++i) {
    SetSignalHandler(kCrashSignalsToTrap[i], SIG_DFL);
  }
  for (int i = 0; i < SB_ARRAY_SIZE_INT(kStopSignalsToTrap); ++i) {
    SetSignalHandler(kStopSignalsToTrap[i], SIG_DFL);
  }
  SetSignalHandler(SIGQUIT, SIG_DFL);
}

}  // namespace starboard
