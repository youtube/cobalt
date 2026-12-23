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

//! Wire-format types and compile-time layout assertions for `&str`, `&[T]`, and
//! `Option<&T>` in guest linear memory.

// Guest support code casts pointers to `u32` and assumes single-threaded
// execution without shared Wasm memory.
#[cfg(not(all(target_arch = "wasm32", not(target_feature = "atomics"))))]
compile_error!("the guest binding is for 32-bit WebAssembly with one thread only");

/// Wire representation of a string or slice: guest address followed by count.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Pair {
    pub address: u32,
    pub count: u32,
}

// Generated glue passes `&str` and `&[T]` directly across the ABI as
// `(address, count)` pairs and reads them back from payloads in place. Rust
// does not guarantee fat-pointer layout, so these `const` assertions fail the
// build if the compiler's layout ever diverges.
#[repr(C)]
#[allow(dead_code)] // Constructed only via transmute.
struct Words {
    address: *const u8,
    count: usize,
}

/// Compile-time check that `&str` is laid out as `(ptr, byte_len)`.
#[allow(dead_code)] // Evaluated only in const blocks.
pub const fn assert_str_layout(text: &str) {
    assert!(size_of::<&str>() == 8 && align_of::<&str>() == 4);
    // SAFETY: Both `&str` and `Words` are 8 bytes.
    let words = unsafe { core::mem::transmute::<&str, Words>(text) };
    // Reading the second word as `usize` also fails const eval if it were a
    // pointer rather than the length.
    assert!(words.count == text.len());
    // SAFETY: Verifies the first word has the same provenance and address.
    assert!(unsafe { words.address.offset_from(text.as_ptr()) } == 0);
}

/// Compile-time check that `&[T]` is laid out as `(ptr, len)`.
/// Generated raw modules invoke this for every struct and enum type.
#[allow(dead_code)] // Evaluated only in const blocks.
pub const fn assert_slice_layout<T>(elements: &[T]) {
    assert!(size_of::<&[T]>() == 8 && align_of::<&[T]>() == 4);
    // SAFETY: Both `&[T]` and `Words` are 8 bytes.
    let words = unsafe { core::mem::transmute::<&[T], Words>(elements) };
    assert!(words.count == elements.len());
    // SAFETY: Verifies the first word has the same provenance and address.
    assert!(unsafe { words.address.offset_from(elements.as_ptr() as *const u8) } == 0);
}

/// Compile-time check that `Option<&T>` is a single 4-byte address.
/// Generated raw modules invoke this for every `OPTIONAL` type.
#[allow(dead_code)] // Evaluated only in const blocks.
pub const fn assert_option_layout<T>() {
    assert!(size_of::<Option<&T>>() == 4 && align_of::<Option<&T>>() == 4);
}

// Verify the null-pointer optimization for `Option<&T>` (None == 0), which the
// ABI relies on for optional values in both directions.
// SAFETY: Both `Option<&u8>` and `usize` are 4 bytes.
const _: () = assert!(unsafe { core::mem::transmute::<Option<&u8>, usize>(None) } == 0);

// Check built-in primitive, string, and nested slice types with non-empty
// values so element count vs. byte length mismatches are also caught.
const _: () = {
    assert_str_layout("ab");
    assert_str_layout("");
    assert_slice_layout::<u8>(&[1, 2, 3]);
    assert_slice_layout::<i8>(&[1, 2, 3]);
    assert_slice_layout::<u16>(&[1, 2, 3]);
    assert_slice_layout::<i16>(&[1, 2, 3]);
    assert_slice_layout::<u32>(&[1, 2, 3]);
    assert_slice_layout::<i32>(&[1, 2, 3]);
    assert_slice_layout::<u64>(&[1, 2, 3]);
    assert_slice_layout::<i64>(&[1, 2, 3]);
    assert_slice_layout::<f32>(&[1.0, 2.0, 3.0]);
    assert_slice_layout::<f64>(&[1.0, 2.0, 3.0]);
    assert_slice_layout::<bool>(&[true, false, true]);
    assert_slice_layout::<&str>(&["a", "bc", ""]);
    assert_slice_layout::<&[u32]>(&[&[1, 2], &[], &[3]]);
};
