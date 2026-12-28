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

//! Generated from runtime.widl. The raw ABI of the interface `runtime`: Wasm
//! values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::runtime;
use crate::runtime_glue;

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_runtime")]
unsafe extern "C" {
    #[link_name = "take"]
    pub(crate) fn cobalt_runtime_take(dst: u32, size: u32, capacity: u32) -> u32;
}

// Exports: the Wasm exports of the guest module. These are the ABI version
// (R4.27) and the run functions (R13.6).
#[unsafe(no_mangle)]
pub extern "C" fn cobalt_runtime_abi_version() -> u32 {
    runtime::COBALT_RUNTIME_ABI_VERSION_MAJOR << 16 | runtime::COBALT_RUNTIME_ABI_VERSION_MINOR
}

#[unsafe(no_mangle)]
pub extern "C" fn cobalt_runtime_run_v(id: u32) {
    runtime_glue::cobalt_runtime_run_v(id)
}

#[unsafe(no_mangle)]
pub extern "C" fn cobalt_runtime_run_vi(id: u32, a0: u32) {
    runtime_glue::cobalt_runtime_run_vi(id, a0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cobalt_runtime_run_vii(id: u32, a0: u32, a1: u32) {
    runtime_glue::cobalt_runtime_run_vii(id, a0, a1)
}

#[unsafe(no_mangle)]
pub extern "C" fn cobalt_runtime_run_viii(id: u32, a0: u32, a1: u32, a2: u32) {
    runtime_glue::cobalt_runtime_run_viii(id, a0, a1, a2)
}
