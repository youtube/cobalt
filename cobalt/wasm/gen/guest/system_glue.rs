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

//! Generated from system.widl. The glue of the interface `system`: the code
//! between the API (`system.rs`) and the raw ABI (`system_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::runtime::CobaltRuntimeHandle;
use crate::runtime_glue;
use crate::system::{
    CobaltSystemPageVisibilityCallback, CobaltSystemTimerCallback, CobaltSystemTimestamp,
};
use crate::system_raw;

// ---- Callback types ----

// typedef void TimerCallback();
pub(crate) fn new_cobalt_system_timer_callback(
    mut f_: impl FnMut() + 'static,
) -> CobaltSystemTimerCallback {
    let run_ = move |()| f_();
    CobaltSystemTimerCallback { id: runtime_glue::CALLBACKS_V.register(run_) }
}

impl Drop for CobaltSystemTimerCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_V.unregister(self.id);
    }
}

// typedef void PageVisibilityCallback(bool visible);
pub(crate) fn new_cobalt_system_page_visibility_callback(
    mut f_: impl FnMut(bool) + 'static,
) -> CobaltSystemPageVisibilityCallback {
    let run_ = move |(visible,): (u32,)| f_(visible != 0);
    CobaltSystemPageVisibilityCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltSystemPageVisibilityCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// ---- Imports ----

// MODULE_IMPORT void monotonic_time(Timestamp* time);
#[inline]
pub(crate) fn cobalt_system_monotonic_time(time: &mut CobaltSystemTimestamp) {
    // SAFETY: the addresses are valid for the call (R12.5, R12.6).
    unsafe { system_raw::cobalt_system_monotonic_time(time as *mut CobaltSystemTimestamp as u32) }
}

// MODULE_IMPORT void wall_time(Timestamp* time);
#[inline]
pub(crate) fn cobalt_system_wall_time(time: &mut CobaltSystemTimestamp) {
    // SAFETY: the addresses are valid for the call (R12.5, R12.6).
    unsafe { system_raw::cobalt_system_wall_time(time as *mut CobaltSystemTimestamp as u32) }
}

// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
#[inline]
pub(crate) fn cobalt_system_set_timer(
    delay_ms: u32,
    repeat: bool,
    callback: &CobaltSystemTimerCallback,
) -> CobaltRuntimeHandle {
    unsafe { system_raw::cobalt_system_set_timer(delay_ms, repeat as u32, callback.id) }
}

// MODULE_IMPORT void cancel_timer(Handle timer);
#[inline]
pub(crate) fn cobalt_system_cancel_timer(timer: CobaltRuntimeHandle) {
    unsafe { system_raw::cobalt_system_cancel_timer(timer) }
}

// MODULE_IMPORT Handle watch_page_visibility(PageVisibilityCallback callback);
#[inline]
pub(crate) fn cobalt_system_watch_page_visibility(
    callback: &CobaltSystemPageVisibilityCallback,
) -> CobaltRuntimeHandle {
    unsafe { system_raw::cobalt_system_watch_page_visibility(callback.id) }
}

// MODULE_IMPORT void unwatch_page_visibility(Handle watch);
#[inline]
pub(crate) fn cobalt_system_unwatch_page_visibility(watch: CobaltRuntimeHandle) {
    unsafe { system_raw::cobalt_system_unwatch_page_visibility(watch) }
}
