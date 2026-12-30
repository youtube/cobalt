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

//! Generated, once for all IDL files. The crate of the guest binding: the
//! support code and the generated files of every interface. It uses `core`
//! and `alloc` only, so it builds with or without the standard library.
//!
//! To change this file, change the IDL files and run
//! cobalt/wasm/tools/regen.py.
#![no_std]

extern crate alloc;

// Support code. Of it, app code uses the wire types only (R17.6). The
// interfaces of a build need not use all of it.
#[allow(dead_code)]
#[path = "../../guest/callbacks.rs"]
mod callbacks;
#[allow(dead_code)]
#[path = "../../guest/payload.rs"]
mod payload;
#[allow(dead_code)]
#[path = "../../guest/wire.rs"]
mod wire;

// A string and an array as they are on the wire: the types of a field and of
// an element (R17.9), which app code uses.
pub use wire::{Slice, Str};

// Generated, three files for each interface. App code sees `<interface>.rs`
// only: `<interface>_raw.rs` and `<interface>_glue.rs` are private.
pub mod buffer_store;
mod buffer_store_glue;
mod buffer_store_raw;
pub mod drm;
mod drm_glue;
mod drm_raw;
pub mod media;
mod media_glue;
mod media_raw;
pub mod player;
mod player_glue;
mod player_raw;
pub mod runtime;
mod runtime_glue;
mod runtime_raw;
pub mod system;
mod system_glue;
mod system_raw;
