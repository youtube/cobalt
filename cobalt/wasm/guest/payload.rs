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

//! Support code. The payload of a call from host to guest (13.3), as the
//! guest receives it.

use alloc::boxed::Box;
use core::cell::Cell;
use core::mem::MaybeUninit;

use crate::runtime_raw;
use crate::wire::Pair;

/// The first size of the buffer that the host is given, and the largest. A
/// payload of more than the largest gets a block of its own, which is freed
/// with the payload.
const FIRST_CAPACITY: usize = 8 * 1024;
const MAX_CAPACITY: usize = 128 * 1024;

// The buffer that the host has (13.4): the host writes a payload there
// itself, if the payload fits, and the guest then calls no `take`. It is a
// block from the heap, in 8-byte units, so that its address is a multiple of
// 8 (R13.13). It has no block, and so a capacity of 0, until the first
// payload: a block exists only once the host was given it. When a payload
// does not fit, the buffer gets a larger block, and it never gets a smaller
// one.
//
// At most one call from host to guest is in progress (R7.15), so one buffer
// is enough. A guest module has one thread, so plain cells are enough.
struct Buffer {
    block: Cell<*mut [MaybeUninit<u64>]>,
    in_use: Cell<bool>,
}
// SAFETY: a guest module has one thread (R14.1: its memory is not shared).
unsafe impl Sync for Buffer {}
static BUFFER: Buffer = Buffer {
    block: Cell::new(core::ptr::slice_from_raw_parts_mut(core::ptr::null_mut(), 0)),
    in_use: Cell::new(false),
};

impl Buffer {
    // The size of the block in bytes: what the host was told.
    fn capacity(&self) -> usize {
        self.block.get().len() * 8
    }

    fn base(&self) -> *mut u8 {
        self.block.get() as *mut u8
    }
}

// A `&str` takes the place of an offset and a size in a payload.
const _: () =
    assert!(size_of::<&str>() == size_of::<Pair>() && align_of::<&str>() == align_of::<Pair>());

/// The payload of the call in progress, in memory of the guest. It lives
/// until the export or the callback returns (R17.32).
///
/// The host writes a string or an array into a payload as an offset and a
/// count (R13.11). The glue *resolves* each of them, once, before it uses the
/// payload: it replaces the offset and the count, in place, by the `&str` or
/// `&[T]` for them. After that the header and the structs in the payload are
/// the Rust types that app code gets, and nothing is copied.
pub struct Payload {
    // The payload's first byte. Its address is a multiple of 8 (R13.13).
    base: *mut u8,
    // The payload's size in bytes.
    size: usize,
    // The payload's own block from the heap, if it is too large for the
    // buffer.
    heap_block: Option<*mut [MaybeUninit<u64>]>,
}

impl Payload {
    /// Gets the payload of the call in progress (13.4). `size` is the payload
    /// size that the host passed. If the payload fits the buffer that the
    /// host has, the host wrote it there already. If not, this is one call to
    /// `take`: into a larger buffer, which the host has from then on, or, for
    /// a payload of more than MAX_CAPACITY bytes, into a block of its own.
    /// Panics if `take` fails (R17.43), or if a payload in the buffer is in
    /// use already, which the glue never does.
    pub fn take(size: u32) -> Payload {
        let size = size as usize;
        // No memory is filled first: the guest reads nothing of a payload
        // but what the host wrote.
        if size > MAX_CAPACITY {
            let block = Box::into_raw(Box::<[u64]>::new_uninit_slice(size.div_ceil(8)));
            let payload = Payload { base: block as *mut u8, size, heap_block: Some(block) };
            // SAFETY: `base` is valid for `size` bytes, and a multiple of 8.
            // A capacity of 0: the block is for this payload only, and the
            // host keeps the buffer that it has.
            let taken =
                unsafe { runtime_raw::cobalt_runtime_take(payload.base as u32, size as u32, 0) };
            assert!(taken != 0, "cobalt_runtime.take failed");
            return payload;
        }
        // Two payloads would have the same memory.
        assert!(!BUFFER.in_use.replace(true), "payload: one is in use already");
        if size > BUFFER.capacity() {
            // Twice the size, or more: the smallest that holds the payload.
            let mut capacity = BUFFER.capacity().max(FIRST_CAPACITY);
            while capacity < size {
                capacity *= 2;
            }
            let block = Box::into_raw(Box::<[u64]>::new_uninit_slice(capacity / 8));
            // SAFETY: `block` is valid for `capacity` bytes, and a multiple of
            // 8. The host writes this payload there, and later ones: the
            // block lives until the host is given another one.
            let taken = unsafe {
                runtime_raw::cobalt_runtime_take(
                    block as *mut u8 as u32,
                    size as u32,
                    capacity as u32,
                )
            };
            assert!(taken != 0, "cobalt_runtime.take failed");
            // The host has the new block: the one before it is freed.
            let old = BUFFER.block.replace(block);
            if !old.is_null() {
                // SAFETY: `old` came from Box::into_raw, and is freed once.
                drop(unsafe { Box::from_raw(old) });
            }
        }
        // Else the host wrote the payload there already: no call.
        Payload { base: BUFFER.base(), size, heap_block: None }
    }

    /// The header: the payload's first bytes, as the struct `H`, resolved in
    /// place.
    ///
    /// # Safety
    /// `H` is the header that the host built for this call (R13.11), and this
    /// is the one call for the payload: the header is not resolved yet. The
    /// lifetimes in `H` are not tied to the payload: the caller gives the
    /// header's values only to functions that take them for any lifetime, so
    /// nothing keeps them after the call.
    pub unsafe fn resolve_header<H: Resolve>(&mut self) -> &H {
        const { assert!(align_of::<H>() <= 8) };
        debug_assert!(size_of::<H>() <= self.size);
        // SAFETY: the caller's condition.
        unsafe {
            H::resolve(self.base as *mut H, self);
            &*(self.base as *const H)
        }
    }

    /// Resolves a field of a struct or of a header, in place: a string, an
    /// array of any depth, or an indirect struct. `at` is its address.
    ///
    /// # Safety
    /// `at` is in this payload, and holds the value as the host wrote it
    /// (R13.11): it is not resolved yet.
    pub unsafe fn resolve_field<T: Resolve>(&mut self, at: *mut T) {
        // SAFETY: the caller's condition.
        unsafe { T::resolve(at, self) }
    }

    // The bytes or elements that the offset and the count at `pair` stand
    // for.
    unsafe fn elements<T>(&mut self, pair: *const Pair) -> *mut [T] {
        // A `&[T]` takes the place of the pair. The payload is aligned to 8,
        // and no type of the binding is aligned to more.
        const {
            assert!(
                size_of::<&[T]>() == size_of::<Pair>() && align_of::<&[T]>() == align_of::<Pair>()
            )
        };
        const { assert!(align_of::<T>() <= 8) };
        debug_assert!({
            let at = pair as usize - self.base as usize;
            at % 4 == 0 && at + 8 <= self.size
        });
        // SAFETY: the caller's condition: an offset and a count are at `pair`.
        let pair = unsafe { pair.read() };
        if pair.count == 0 {
            // The offset carries no information (R11.7).
            return core::ptr::slice_from_raw_parts_mut(
                core::ptr::NonNull::<T>::dangling().as_ptr(),
                0,
            );
        }
        debug_assert!(
            pair.address as usize % align_of::<T>() == 0
                && pair.address as usize + pair.count as usize * size_of::<T>() <= self.size
        );
        // SAFETY: the host put `count` elements at this offset of the payload
        // (R13.11).
        let first = unsafe { self.base.add(pair.address as usize) as *mut T };
        core::ptr::slice_from_raw_parts_mut(first, pair.count as usize)
    }
}

/// A type that a payload can hold. A plain type is right as the host wrote
/// it: `impl Resolve for T {}`. A string, an array and an indirect struct
/// set `PLAIN` to false, and `resolve` replaces their offsets and counts by
/// references, in place (R17.33).
pub(crate) trait Resolve {
    /// False for a type that `resolve` changes. An array of plain elements
    /// has no loop over them.
    const PLAIN: bool = true;

    /// # Safety
    /// `at` is in `payload`, and holds the value as the host wrote it
    /// (R13.11): it is not resolved yet.
    unsafe fn resolve(_at: *mut Self, _payload: &mut Payload) {}
}

/// `plain!(A, B);` is `impl Resolve for A {}` and `impl Resolve for B {}`:
/// the types are plain. The glue has one for the enums and the plain structs
/// of its interface.
macro_rules! plain {
    ($($t:ty),* $(,)?) => {
        $(impl $crate::payload::Resolve for $t {})*
    };
}
// The interfaces of a build need not have an enum or a plain struct.
#[allow(unused_imports)]
pub(crate) use plain;

plain!(u8, i8, u16, i16, u32, i32, u64, i64, f32, f64, bool);

/// A fixed-size array: its elements are plain (R6.21).
impl<T: Resolve, const N: usize> Resolve for [T; N] {
    const PLAIN: bool = {
        assert!(T::PLAIN);
        true
    };
}

/// A string: the text where it is in the payload. It is not checked for
/// UTF-8 (R17.34).
impl Resolve for &str {
    const PLAIN: bool = false;

    unsafe fn resolve(at: *mut Self, payload: &mut Payload) {
        // SAFETY: the caller's condition, and the host sends valid UTF-8
        // (R6.27).
        unsafe {
            let bytes = payload.elements::<u8>(at as *const Pair);
            at.write(core::str::from_utf8_unchecked(&*bytes));
        }
    }
}

/// An array: first each element, if the elements are not plain, then the
/// array itself, which is the elements where they are in the payload.
impl<T: Resolve> Resolve for &[T] {
    const PLAIN: bool = false;

    unsafe fn resolve(at: *mut Self, payload: &mut Payload) {
        // SAFETY: the caller's condition. No other string or array of the
        // payload uses the elements (R13.11).
        unsafe {
            let elements = payload.elements::<T>(at as *const Pair);
            if !T::PLAIN {
                for i in 0..elements.len() {
                    T::resolve((elements as *mut T).add(i), payload);
                }
            }
            // After the elements: they do not change once there is a
            // reference to them.
            at.write(&*elements);
        }
    }
}

impl Drop for Payload {
    fn drop(&mut self) {
        match self.heap_block {
            // SAFETY: `block` came from Box::into_raw, and is freed once.
            Some(block) => drop(unsafe { Box::from_raw(block) }),
            None => BUFFER.in_use.set(false),
        }
    }
}
