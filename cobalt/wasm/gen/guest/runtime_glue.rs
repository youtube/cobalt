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

//! Generated from runtime.widl. The glue of the interface `runtime`: the
//! callbacks in use, and what the run functions do.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::callbacks::Registry;

// The callbacks in use, by signature (R13.5). The first type is a tuple of
// the run function's parameters after the id, and the second is its result.
// The number is the tag of the signature, which a slot of the table of
// callbacks holds (callbacks.rs).
// SAFETY: each registry has a tag of its own.
pub(crate) static CALLBACKS_V: Registry<(), ()> = unsafe { Registry::new(1) };
pub(crate) static CALLBACKS_VI: Registry<(u32,), ()> = unsafe { Registry::new(2) };
pub(crate) static CALLBACKS_VII: Registry<(u32, u32), ()> = unsafe { Registry::new(3) };
pub(crate) static CALLBACKS_VIII: Registry<(u32, u32, u32), ()> = unsafe { Registry::new(4) };

// The run functions (R13.6). An id that is not in use for the signature does
// nothing (R13.8).
pub(crate) fn cobalt_runtime_run_v(id: u32) {
    CALLBACKS_V.run(id, ())
}

pub(crate) fn cobalt_runtime_run_vi(id: u32, a0: u32) {
    CALLBACKS_VI.run(id, (a0,))
}

pub(crate) fn cobalt_runtime_run_vii(id: u32, a0: u32, a1: u32) {
    CALLBACKS_VII.run(id, (a0, a1))
}

pub(crate) fn cobalt_runtime_run_viii(id: u32, a0: u32, a1: u32, a2: u32) {
    CALLBACKS_VIII.run(id, (a0, a1, a2))
}
