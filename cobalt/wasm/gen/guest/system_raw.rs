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

//! Generated from system.widl. The raw ABI of the interface `system`: Wasm
//! values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_system")]
unsafe extern "C" {
    #[link_name = "monotonic_time"]
    pub(crate) fn cobalt_system_monotonic_time(time: u32);
    #[link_name = "wall_time"]
    pub(crate) fn cobalt_system_wall_time(time: u32);
    #[link_name = "set_timer"]
    pub(crate) fn cobalt_system_set_timer(delay_ms: u32, repeat: u32, callback: u32) -> u32;
    #[link_name = "cancel_timer"]
    pub(crate) fn cobalt_system_cancel_timer(timer: u32);
    #[link_name = "watch_page_visibility"]
    pub(crate) fn cobalt_system_watch_page_visibility(callback: u32) -> u32;
    #[link_name = "unwatch_page_visibility"]
    pub(crate) fn cobalt_system_unwatch_page_visibility(watch: u32);
}
