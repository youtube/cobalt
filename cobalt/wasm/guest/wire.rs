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

//! Wire-format types for strings and arrays, and compile-time layout
//! assertions for `Option<&T>`, in guest linear memory.

use core::fmt;
use core::marker::PhantomData;
use core::ops::Deref;

// Guest support code casts pointers to `u32` and assumes single-threaded
// execution without shared Wasm memory.
#[cfg(not(all(target_arch = "wasm32", not(target_feature = "atomics"))))]
compile_error!("the guest binding is for 32-bit WebAssembly with one thread only");

// A string and an array are an address and a count on the wire. `Str` and
// `Slice` have that layout, which `#[repr(C)]` guarantees: the binding does not
// use the layout of `&str` or `&[T]`, which Rust does not define. Generated
// structs and payload headers hold the two types where the wire has a pair.

/// A string as it is on the wire: the guest address of its bytes, followed by
/// their count. It borrows the string for `'a`, as a `&'a str` does.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Str<'a> {
    address: u32,
    count: u32,
    _borrow: PhantomData<&'a str>,
}

impl<'a> Str<'a> {
    /// An empty string, for a constant: `new()` can't be called in one. Its
    /// address is not 0, as `as_str()` needs, and the host does not read it
    /// (R11.7).
    pub const EMPTY: Self = Str { address: 1, count: 0, _borrow: PhantomData };

    /// Makes the wire form of `text`. Nothing is copied.
    #[inline]
    pub fn new(text: &'a str) -> Str<'a> {
        Str {
            address: text.as_ptr().expose_provenance() as u32,
            count: text.len() as u32,
            _borrow: PhantomData,
        }
    }

    /// Returns the string. Nothing is copied.
    #[inline]
    pub fn as_str(&self) -> &'a str {
        let address = core::ptr::with_exposed_provenance::<u8>(self.address as usize);
        // SAFETY: The fields are private, so the value is `EMPTY`, or was
        // made by `new()` from a `&'a str`, or was written by the host, which
        // stores the non-zero address and the count of UTF-8 bytes that stay
        // valid for `'a` (R13.11).
        unsafe {
            core::str::from_utf8_unchecked(core::slice::from_raw_parts(
                address,
                self.count as usize,
            ))
        }
    }
}

impl<'a> From<&'a str> for Str<'a> {
    #[inline]
    fn from(text: &'a str) -> Str<'a> {
        Str::new(text)
    }
}

impl Deref for Str<'_> {
    type Target = str;

    #[inline]
    fn deref(&self) -> &str {
        self.as_str()
    }
}

impl fmt::Debug for Str<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Debug::fmt(self.as_str(), f)
    }
}

/// An array as it is on the wire: the guest address of its first element,
/// followed by the count of elements. It borrows the array for `'a`, as a
/// `&'a [T]` does.
#[repr(C)]
pub struct Slice<'a, T> {
    address: u32,
    count: u32,
    _borrow: PhantomData<&'a [T]>,
}

// Not derived: a derive would ask for `T: Copy`.
impl<T> Clone for Slice<'_, T> {
    #[inline]
    fn clone(&self) -> Self {
        *self
    }
}

impl<T> Copy for Slice<'_, T> {}

impl<'a, T> Slice<'a, T> {
    /// An empty array, for a constant: `new()` can't be called in one. Its
    /// address is not 0 and is aligned, as `as_slice()` needs, and the host
    /// does not read it (R11.7).
    pub const EMPTY: Self =
        Slice { address: align_of::<T>() as u32, count: 0, _borrow: PhantomData };

    /// Makes the wire form of `elements`. Nothing is copied.
    #[inline]
    pub fn new(elements: &'a [T]) -> Slice<'a, T> {
        Slice {
            address: elements.as_ptr().expose_provenance() as u32,
            count: elements.len() as u32,
            _borrow: PhantomData,
        }
    }

    /// Returns the array. Nothing is copied.
    #[inline]
    pub fn as_slice(&self) -> &'a [T] {
        let address = core::ptr::with_exposed_provenance::<T>(self.address as usize);
        // SAFETY: The fields are private, so the value is `EMPTY`, or was
        // made by `new()` from a `&'a [T]`, or was written by the host, which
        // stores the non-zero, aligned address and the count of elements that
        // stay valid for `'a` (R13.11).
        unsafe { core::slice::from_raw_parts(address, self.count as usize) }
    }
}

impl<'a, T> From<&'a [T]> for Slice<'a, T> {
    #[inline]
    fn from(elements: &'a [T]) -> Slice<'a, T> {
        Slice::new(elements)
    }
}

impl<T> Deref for Slice<'_, T> {
    type Target = [T];

    #[inline]
    fn deref(&self) -> &[T] {
        self.as_slice()
    }
}

impl<T: fmt::Debug> fmt::Debug for Slice<'_, T> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Debug::fmt(self.as_slice(), f)
    }
}

// Both are the pair of the wire: 8 bytes, aligned to 4.
const _: () = assert!(size_of::<Str<'_>>() == 8 && align_of::<Str<'_>>() == 4);
const _: () = assert!(size_of::<Slice<'_, u64>>() == 8 && align_of::<Slice<'_, u64>>() == 4);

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
