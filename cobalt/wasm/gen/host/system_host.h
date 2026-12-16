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

// A point in time, in microseconds.
using CobaltSystemTimestamp = int64_t;

// What a timer runs. It has no parameters and no result: whatever it needs
// is in the guest's closure.
// typedef void TimerCallback();
using CobaltSystemTimerCallback = base::RepeatingCallback<void()>;

// Imports: the host implements these.

// Gives the time on a clock that never goes back and does not jump when the
// clock of the device is set. Its zero is not defined: use it to measure how
// long something takes.
// MODULE_IMPORT void monotonic_time(Timestamp* time);
void cobalt_system_monotonic_time(const WasmEnvPtr& env,
                                  CobaltSystemTimestamp* time);

// Gives the time of the wall clock: the time since 1970-01-01 00:00:00 UTC.
// It can jump, in either direction, when the clock of the device is set.
// MODULE_IMPORT void wall_time(Timestamp* time);
void cobalt_system_wall_time(const WasmEnvPtr& env,
                             CobaltSystemTimestamp* time);

// Runs `callback` on the instance's thread when at least `delay_ms`
// milliseconds have passed: once, or with `repeat` again and again, with at
// least `delay_ms` between two runs, until the timer is cancelled. The guest
// keeps the callback until it has run, for a timer that runs once, or until
// the timer is cancelled. The result is the handle of the timer.
// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
CobaltRuntimeHandle cobalt_system_set_timer(const WasmEnvPtr& env,
                                            uint32_t delay_ms,
                                            bool repeat,
                                            CobaltSystemTimerCallback callback);

// Cancels a timer: its callback will not run again. The callback of a timer
// can cancel that timer. It does nothing if the timer has run, for a timer
// that runs once, or is cancelled already.
// MODULE_IMPORT void cancel_timer(Handle timer);
void cobalt_system_cancel_timer(const WasmEnvPtr& env,
                                CobaltRuntimeHandle timer);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
