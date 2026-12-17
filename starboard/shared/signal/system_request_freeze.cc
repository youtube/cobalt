// Copyright 2020 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/shared/signal/system_request_freeze.h"

#include <atomic>

// clang-format off
#include "starboard/system.h"
// clang-format on

#include "starboard/shared/signal/signal_internal.h"
#include "starboard/shared/starboard/application.h"

#if BUILDFLAG(IS_STARBOARD)
#include "starboard/loader_app/pending_restart.h"
#endif

namespace {

void DefaultStopProcess() {
  raise(SIGSTOP);
}

std::atomic<starboard::FreezeDoneStopHandler> g_stop_handler{
    &DefaultStopProcess};

}  // namespace

namespace starboard {

FreezeDoneStopHandler SetFreezeDoneStopHandlerForTesting(
    FreezeDoneStopHandler handler) {
  return g_stop_handler.exchange(handler ? handler : &DefaultStopProcess,
                                 std::memory_order_acq_rel);
}

}  // namespace starboard

void FreezeDone(void* /*context*/) {
  // Only stop execution if this Freeze event genuinely transitioned the
  // application into kStateFrozen and no wakeup (Focus/Reveal/Unfreeze) or
  // Stop has been requested since this Freeze was enqueued.
  auto* app = starboard::Application::GetIfExists();
  if (!app || !app->ShouldSuspendAfterFreeze()) {
    return;
  }

  // Stop all thread execution after fully transitioning into Frozen.
  // This would stop the platform's background thread, such as:
  // application android thread for android platforms. Which may not
  // be the correct expected behavior, since application android is
  // for listening the callbacks from android main thread.
  // Note: a narrow, irreducible POSIX user-space TOCTOU window remains between
  // ShouldSuspendAfterFreeze() returning true above and raise(SIGSTOP) entering
  // the kernel; a wake or stop signal delivered in those few instructions can
  // still be handled before the stop takes effect.
  g_stop_handler.load(std::memory_order_acquire)();
}

void SbSystemRequestFreeze() {
  auto* app = starboard::Application::GetIfExists();
  if (!app) {
    return;
  }
#if BUILDFLAG(IS_STARBOARD)
  if (::loader_app::IsPendingRestart()) {
    SbLogRawFormatF("\nPending update restart . Stopping.\n");
    SbLogFlush();
    app->Stop(0);
  } else {
    // Let the platform decide if directly transit into Frozen.
    app->Freeze(NULL, &FreezeDone);
  }
#else
  // Let the platform decide if directly transit into Frozen.
  app->Freeze(NULL, &FreezeDone);
#endif  // BUILDFLAG(IS_STARBOARD)
}
