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

// A point in time, in microseconds.
pub type CobaltSystemTimestamp = i64;

// What a timer runs. It has no parameters and no result: whatever it needs
// is in the guest's closure.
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

// Gives the time on a clock that never goes back and does not jump when the
// clock of the device is set. Its zero is not defined: use it to measure how
// long something takes.
// MODULE_IMPORT void monotonic_time(Timestamp* time);
#[inline]
pub fn cobalt_system_monotonic_time(time: &mut CobaltSystemTimestamp) {
    system_glue::cobalt_system_monotonic_time(time)
}

// Gives the time of the wall clock: the time since 1970-01-01 00:00:00 UTC.
// It can jump, in either direction, when the clock of the device is set.
// MODULE_IMPORT void wall_time(Timestamp* time);
#[inline]
pub fn cobalt_system_wall_time(time: &mut CobaltSystemTimestamp) {
    system_glue::cobalt_system_wall_time(time)
}

// Runs `callback` on the instance's thread when at least `delay_ms`
// milliseconds have passed: once, or with `repeat` again and again, with at
// least `delay_ms` between two runs, until the timer is cancelled. The guest
// keeps the callback until it has run, for a timer that runs once, or until
// the timer is cancelled. The result is the handle of the timer.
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

// Cancels a timer: its callback will not run again. The callback of a timer
// can cancel that timer. It does nothing if the timer has run, for a timer
// that runs once, or is cancelled already.
// MODULE_IMPORT void cancel_timer(Handle timer);
#[inline]
pub fn cobalt_system_cancel_timer(timer: CobaltRuntimeHandle) {
    system_glue::cobalt_system_cancel_timer(timer)
}
