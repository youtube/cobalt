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

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
