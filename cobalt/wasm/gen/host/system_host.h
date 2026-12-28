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

// Generated from system.widl. The host API of the interface `system`: its
// constants and types, and the functions that host code implements (imports)
// and calls (exports). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
#define COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_

#include <stdint.h>

#include "base/functional/callback.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// Point in time, in microseconds.
using CobaltSystemTimestamp = int64_t;

// Callback invoked when a timer fires.
// typedef void TimerCallback();
using CobaltSystemTimerCallback = base::RepeatingCallback<void()>;

// Callback invoked when the page of the instance becomes hidden (`visible` is
// false) or visible again (`visible` is true).
//
// Hidden asks the guest to destroy its players: the system may take the video
// surface away while the page is hidden. Visible tells it that it can create
// new ones. The host does neither for the guest. If a guest keeps a player
// while the page is hidden, its audio may go on, and its picture may stay black
// when the page is visible again. The host may stop running the guest soon
// after the page is hidden, so the guest should destroy its players in this
// call and not in a later task.
// typedef void PageVisibilityCallback(bool visible);
using CobaltSystemPageVisibilityCallback =
    base::RepeatingCallback<void(bool visible)>;

// Imports: the host implements these.

// Writes the current monotonic clock time to `time`. Never moves backward and
// is unaffected by wall-clock adjustments; its epoch is unspecified.
// MODULE_IMPORT void monotonic_time(Timestamp* time);
void cobalt_system_monotonic_time(const WasmEnvPtr& env,
                                  CobaltSystemTimestamp* time);

// Writes the current wall-clock time (microseconds since 1970-01-01 UTC) to
// `time`. May jump forward or backward when the system clock changes.
// MODULE_IMPORT void wall_time(Timestamp* time);
void cobalt_system_wall_time(const WasmEnvPtr& env,
                             CobaltSystemTimestamp* time);

// Schedules `callback` on the instance's thread after at least `delay_ms`
// milliseconds. If `repeat` is true, fires periodically with at least
// `delay_ms` between invocations until cancelled. The callback remains
// registered until it fires (one-shot) or is cancelled. Returns the timer
// handle.
// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
CobaltRuntimeHandle cobalt_system_set_timer(const WasmEnvPtr& env,
                                            uint32_t delay_ms,
                                            bool repeat,
                                            CobaltSystemTimerCallback callback);

// Cancels `timer` so its callback will not run again. Safe to call from within
// the timer's own callback; no-op if already fired or cancelled.
// MODULE_IMPORT void cancel_timer(Handle timer);
void cobalt_system_cancel_timer(const WasmEnvPtr& env,
                                CobaltRuntimeHandle timer);

// Runs `callback` on the instance's thread each time the page becomes hidden or
// visible. If the page is hidden already, the first call, with false, follows
// soon after this import returns; if it is visible, there is no call until it
// is hidden. Two calls in a row never have the same value. The callback remains
// registered until unwatch_page_visibility(). Returns the handle of the watch.
//
// If the page became hidden or visible while the worker thread was starting,
// the guest may be told the old state, until the next change. So if the page
// asks the guest to play, the guest should not refuse because of a first false.
// MODULE_IMPORT Handle watch_page_visibility(PageVisibilityCallback callback);
CobaltRuntimeHandle cobalt_system_watch_page_visibility(
    const WasmEnvPtr& env,
    CobaltSystemPageVisibilityCallback callback);

// Ends `watch` so its callback will not run again. Safe to call from within the
// callback; no-op if already ended.
// MODULE_IMPORT void unwatch_page_visibility(Handle watch);
void cobalt_system_unwatch_page_visibility(const WasmEnvPtr& env,
                                           CobaltRuntimeHandle watch);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
