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
use core::cell::{Cell, UnsafeCell};
use core::mem::MaybeUninit;

use crate::runtime_raw;
use crate::wire::Pair;

/// A payload of up to this many bytes is taken into the static buffer. A
/// larger one gets a block from the heap, which is freed with the payload.
const STATIC_BUFFER_SIZE: usize = 8 * 1024;

// The static buffer, in 8-byte units, so that its address is a multiple of 8
// (R13.13). At most one call from host to guest is in progress (R7.15), so
// one is enough. A guest module has one thread, so plain cells are enough.
struct StaticBuffer {
    units: UnsafeCell<[MaybeUninit<u64>; STATIC_BUFFER_SIZE / 8]>,
    in_use: Cell<bool>,
}
// SAFETY: a guest module has one thread (R14.1: its memory is not shared).
unsafe impl Sync for StaticBuffer {}
static STATIC_BUFFER: StaticBuffer = StaticBuffer {
    units: UnsafeCell::new([MaybeUninit::uninit(); STATIC_BUFFER_SIZE / 8]),
    in_use: Cell::new(false),
};

// A `&str` takes the place of an offset and a size in a payload.
const _: () =
    assert!(size_of::<&str>() == size_of::<Pair>() && align_of::<&str>() == align_of::<Pair>());

/// The payload of the call in progress, in memory of the guest. It lives
/// until the export or the callback returns (R17.33).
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
    // The payload's block from the heap, if it did not fit in the static
    // buffer.
    heap_block: Option<*mut [MaybeUninit<u64>]>,
}

impl Payload {
    /// Takes the payload of the call in progress: one call to `take` (13.4).
    /// `size` is the payload size that the host passed. Panics if `take`
    /// fails (R17.45), or if a payload in the static buffer is in use already,
    /// which the glue never does.
    pub fn take(size: u32) -> Payload {
        let size = size as usize;
        // The memory is not filled first: the host writes every byte of the
        // payload (R13.14).
        let (base, heap_block) = if size <= STATIC_BUFFER_SIZE {
            // Two payloads would have the same memory.
            assert!(!STATIC_BUFFER.in_use.replace(true), "payload: one is in use already");
            (STATIC_BUFFER.units.get() as *mut u8, None)
        } else {
            let block = Box::into_raw(Box::<[u64]>::new_uninit_slice(size.div_ceil(8)));
            (block as *mut u8, Some(block))
        };
        let payload = Payload { base, size, heap_block };
        // SAFETY: `base` is valid for `size` bytes, and a multiple of 8.
        let taken = unsafe { runtime_raw::cobalt_runtime_take(base as u32, size as u32) };
        assert!(taken != 0, "cobalt_runtime.take failed");
        payload
    }

    /// The address of the header: the payload's first bytes, as the struct
    /// `H`. For the `resolve` functions.
    pub fn header_ptr<H>(&mut self) -> *mut H {
        const { assert!(align_of::<H>() <= 8) };
        debug_assert!(size_of::<H>() <= self.size);
        self.base as *mut H
    }

    /// The header, after its strings and arrays are resolved.
    ///
    /// # Safety
    /// `H` is the header that the host built for this call (R13.11), and each
    /// string and array of it is resolved. The lifetimes in `H` are not tied
    /// to the payload: the caller gives the header's values only to functions
    /// that take them for any lifetime, so nothing keeps them after the call.
    pub unsafe fn header<H>(&self) -> &H {
        const { assert!(align_of::<H>() <= 8) };
        debug_assert!(size_of::<H>() <= self.size);
        // SAFETY: the caller's condition.
        unsafe { &*(self.base as *const H) }
    }

    /// Resolves a string: replaces the offset and the size at `at` by the
    /// `&str` for them, which is the text where it is in the payload. The
    /// text is not checked for UTF-8 (R17.35).
    ///
    /// # Safety
    /// `at` is in this payload, and holds a string as the host wrote it
    /// (R13.11): it is not resolved yet.
    pub unsafe fn resolve_str(&mut self, at: *mut &str) {
        // SAFETY: the caller's condition, and the host sends valid UTF-8
        // (R6.27).
        unsafe {
            let bytes = self.elements::<u8>(at as *const Pair);
            at.write(core::str::from_utf8_unchecked(&*bytes));
        }
    }

    /// Resolves an array of a plain type: replaces the offset and the count
    /// at `at` by the `&[T]` for them, which is the elements where they are
    /// in the payload.
    ///
    /// # Safety
    /// `at` is in this payload, and holds an array as the host wrote it
    /// (R13.11): it is not resolved yet. Its elements have the layout of `T`.
    pub unsafe fn resolve_slice<T>(&mut self, at: *mut &[T]) {
        // SAFETY: the caller's condition.
        unsafe {
            let elements = self.elements::<T>(at as *const Pair);
            at.write(&*elements);
        }
    }

    /// Resolves an array whose elements are not plain: first each element,
    /// with `resolve_element(payload, address of the element)`, then the
    /// array itself, as `resolve_slice` does.
    ///
    /// # Safety
    /// As for `resolve_slice`. No other string or array of the payload uses
    /// the elements (R13.11), and `resolve_element` resolves one element.
    pub unsafe fn resolve_slice_with<T>(
        &mut self,
        at: *mut &[T],
        mut resolve_element: impl FnMut(&mut Payload, *mut T),
    ) {
        // SAFETY: the caller's condition.
        unsafe {
            let elements = self.elements::<T>(at as *const Pair);
            for i in 0..elements.len() {
                resolve_element(self, (elements as *mut T).add(i));
            }
            // After the elements: they do not change once there is a
            // reference to them.
            at.write(&*elements);
        }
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

impl Drop for Payload {
    fn drop(&mut self) {
        match self.heap_block {
            // SAFETY: `block` came from Box::into_raw, and is freed once.
            Some(block) => drop(unsafe { Box::from_raw(block) }),
            None => STATIC_BUFFER.in_use.set(false),
        }
    }
}
