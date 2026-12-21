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

//! Support code. A string or a variable-length array as it is stored in
//! memory, and the check that a `&str` and a `&[T]` are stored so. And the
//! check that an `Option<&T>` is stored as an optional value is
//! (cobalt/wasm/cobalt_wasm_idl_spec.md).

// An address is a `u32` here, and a pointer is cast to one. That is exact
// only where a pointer has 32 bits, as in a guest module (R11.1). The support
// code also relies on the guest having one thread (R14.1).
#[cfg(not(all(target_arch = "wasm32", not(target_feature = "atomics"))))]
compile_error!("the guest binding is for 32-bit WebAssembly with one thread only");

/// An address and a count: a string or a variable-length array as it is in
/// memory, and so in a payload too (R13.11).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Pair {
    pub address: u32,
    pub count: u32,
}

// The glue passes a `&str` and a `&[T]` to the host as they are in memory, and
// the host reads each as an address and then a count. The host writes them so
// into a payload too, and the glue reads them there as a `&str` and a `&[T]`
// (R17.33). The Rust language does not promise that layout: it is what the
// the compiler does. So it is checked here, and in the raw files, on values
// that the compiler lays out. With a compiler that differs, the crate does
// not compile.
#[repr(C)]
#[allow(dead_code)] // Made by `transmute` only.
struct Words {
    address: *const u8,
    count: usize,
}

/// Checks that `text`, a `&str`, is in memory the address of its first byte
/// and then its size in bytes. The compiler evaluates it: it is called from
/// `const` blocks only.
#[allow(dead_code)] // Called only while the crate is compiled.
pub const fn assert_str_layout(text: &str) {
    // Two words of 4 bytes, and nothing else.
    assert!(size_of::<&str>() == 8 && align_of::<&str>() == 4);
    // SAFETY: both types have 8 bytes.
    let words = unsafe { core::mem::transmute::<&str, Words>(text) };
    // The second word is the size. If it were an address, the compiler could
    // not read it as a number, and reports an error.
    assert!(words.count == text.len());
    // The first word is the address of the text.
    // SAFETY: if it is, the two are the same address.
    assert!(unsafe { words.address.offset_from(text.as_ptr()) } == 0);
}

/// Checks that `elements`, a `&[T]`, is in memory the address of its first
/// element and then the count of its elements. The compiler evaluates it: it
/// is called from `const` blocks only. The raw files call it with `&[]` for
/// each struct and each enum.
#[allow(dead_code)] // Called only while the crate is compiled.
pub const fn assert_slice_layout<T>(elements: &[T]) {
    assert!(size_of::<&[T]>() == 8 && align_of::<&[T]>() == 4);
    // SAFETY: both types have 8 bytes.
    let words = unsafe { core::mem::transmute::<&[T], Words>(elements) };
    assert!(words.count == elements.len());
    // SAFETY: if the first word is the address, the two are the same address.
    assert!(unsafe { words.address.offset_from(elements.as_ptr() as *const u8) } == 0);
}

/// Checks that an `Option<&T>` is in memory one address, as an optional value
/// is. The compiler evaluates it: it is called from `const` blocks only. The
/// raw files call it for each type that an OPTIONAL names.
#[allow(dead_code)] // Called only while the crate is compiled.
pub const fn assert_option_layout<T>() {
    assert!(size_of::<Option<&T>>() == 4 && align_of::<Option<&T>>() == 4);
}

// The glue passes an `Option<&T>` to the host as it is in memory, and the host
// reads it as an address, which is 0 if there is no value. The host writes it
// so into a payload too (R17.33). The Rust language promises that layout, and
// layout, and that `None` is the address 0. It is checked here all the same,
// as the layout of a `&str` is.
// SAFETY: both types have 4 bytes.
const _: () = assert!(unsafe { core::mem::transmute::<Option<&u8>, usize>(None) } == 0);

// The types that are not generated: text, the number types, `bool`, an array
// of strings, and an array of arrays. With values, so that a count in bytes
// is found too.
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
