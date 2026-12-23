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

//! Generated from system.widl. The API of the interface `system`, for app
//! code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::runtime::CobaltRuntimeHandle;
use crate::system_glue;

// Point in time, in microseconds.
pub type CobaltSystemTimestamp = i64;

// Callback invoked when a timer fires.
// typedef void TimerCallback();
pub struct CobaltSystemTimerCallback {
    pub(crate) id: u32,
}

impl CobaltSystemTimerCallback {
    pub fn new(f: impl FnMut() + 'static) -> CobaltSystemTimerCallback {
        system_glue::new_cobalt_system_timer_callback(f)
    }
}

// Imports: app code calls these.

// Writes the current monotonic clock time to `time`. Never moves backward and
// is unaffected by wall-clock adjustments; its epoch is unspecified.
// MODULE_IMPORT void monotonic_time(Timestamp* time);
#[inline]
pub fn cobalt_system_monotonic_time(time: &mut CobaltSystemTimestamp) {
    system_glue::cobalt_system_monotonic_time(time)
}

// Writes the current wall-clock time (microseconds since 1970-01-01 UTC) to
// `time`. May jump forward or backward when the system clock changes.
// MODULE_IMPORT void wall_time(Timestamp* time);
#[inline]
pub fn cobalt_system_wall_time(time: &mut CobaltSystemTimestamp) {
    system_glue::cobalt_system_wall_time(time)
}

// Schedules `callback` on the instance's thread after at least `delay_ms`
// milliseconds. If `repeat` is true, fires periodically with at least
// `delay_ms` between invocations until cancelled. The callback remains
// registered until it fires (one-shot) or is cancelled. Returns the timer
// handle.
// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
#[inline]
pub fn cobalt_system_set_timer(
    delay_ms: u32,
    repeat: bool,
    callback: &CobaltSystemTimerCallback,
) -> CobaltRuntimeHandle {
    system_glue::cobalt_system_set_timer(delay_ms, repeat, callback)
}

// Cancels `timer` so its callback will not run again. Safe to call from within
// the timer's own callback; no-op if already fired or cancelled.
// MODULE_IMPORT void cancel_timer(Handle timer);
#[inline]
pub fn cobalt_system_cancel_timer(timer: CobaltRuntimeHandle) {
    system_glue::cobalt_system_cancel_timer(timer)
}
