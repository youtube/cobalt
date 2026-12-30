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

//! Guest-side handling of host-to-guest call payloads.

use alloc::boxed::Box;
use core::cell::Cell;
use core::mem::MaybeUninit;

use crate::runtime_raw;
use crate::wire::Pair;

// Allocates an 8-byte-aligned uninitialized block of at least `size` bytes.
// Uninitialized memory is safe because the guest only reads bytes written by
// the host.
fn new_block(size: usize) -> *mut u8 {
    Box::into_raw(Box::<[u64]>::new_uninit_slice(size.div_ceil(8))) as *mut u8
}

// Frees a block allocated by `new_block`. Marked `#[cold]` since buffer growth
// and oversized payloads are uncommon.
//
// # Safety
// `base` must have been returned by `new_block(size)` and freed at most once.
#[cold]
unsafe fn free_block(base: *mut u8, size: usize) {
    let block =
        core::ptr::slice_from_raw_parts_mut(base as *mut MaybeUninit<u64>, size.div_ceil(8));
    // SAFETY: Guaranteed by caller.
    drop(unsafe { Box::from_raw(block) });
}

// Reusable payload buffer registered with the host. The host writes payloads
// directly here when they fit, avoiding a `take` call. Grows monotonically up
// to `MAX_CAPACITY`; larger payloads get a dedicated temporary block.
//
// Single-threaded and non-reentrant (at most one host-to-guest call is active
// at a time, checked by host DCHECKs), so `Cell` suffices.
struct Buffer {
    base: Cell<*mut u8>,
    capacity: Cell<usize>,
}
// SAFETY: Guest modules are single-threaded (no shared memory).
unsafe impl Sync for Buffer {}
static BUFFER: Buffer = Buffer { base: Cell::new(core::ptr::null_mut()), capacity: Cell::new(0) };

impl Buffer {
    // Initial and maximum sizes of the reusable payload buffer.
    const FIRST_CAPACITY: usize = 8 * 1024;
    const MAX_CAPACITY: usize = 128 * 1024;

    fn base(&self) -> *mut u8 {
        self.base.get()
    }

    // Current capacity in bytes known to the host.
    fn capacity(&self) -> usize {
        self.capacity.get()
    }

    // Payloads larger than this use a dedicated temporary block.
    fn max_capacity(&self) -> usize {
        Self::MAX_CAPACITY
    }

    // Replaces the buffer with an exponentially grown block holding at least
    // `size` bytes (<= `max_capacity()`). Frees the old block first so the
    // allocator can reuse it; the caller notifies the host via `take`.
    //
    // # Safety
    // No `Payload` in the buffer may be alive.
    unsafe fn grow(&self, size: usize) {
        debug_assert!(size > self.capacity() && size <= self.max_capacity());
        if !self.base().is_null() {
            // SAFETY: `base` was allocated with `new_block(capacity)`.
            unsafe { free_block(self.base(), self.capacity()) };
        }
        let mut capacity = Self::FIRST_CAPACITY;
        while capacity < size {
            capacity *= 2;
        }
        self.base.set(new_block(capacity));
        self.capacity.set(capacity);
    }
}

// `&str` must match `Pair` layout (address + byte length) used in payloads.
const _: () =
    assert!(size_of::<&str>() == size_of::<Pair>() && align_of::<&str>() == align_of::<Pair>());

// Out of line, so that every header type shares one copy of the panic.
#[cold]
#[inline(never)]
fn panic_short_payload() -> ! {
    panic!("a payload is smaller than its header");
}

/// Host-to-guest call payload in guest linear memory, valid until the export or
/// callback returns.
///
/// The host writes strings and slices using the same `(address, count)` layout
/// as `&str` and `&[T]`, so payload headers and nested structs are read
/// directly as Rust types with zero copying.
pub struct Payload {
    // 8-byte-aligned start of the payload.
    base: *mut u8,
    // Payload size in bytes.
    size: usize,
    // True if allocated separately (exceeded `Buffer::MAX_CAPACITY`).
    own_block: bool,
}

impl Payload {
    /// Acquires the current host-to-guest call's payload of `size` bytes.
    ///
    /// Fast path: if `size` fits in the registered buffer, the host has already
    /// written the payload there. Otherwise calls `cobalt_runtime.take`
    /// (growing the buffer or allocating a one-off block) and panics on
    /// failure.
    ///
    /// # Safety
    /// No other `Payload` may be alive. The glue of a host-to-guest call takes
    /// the payload once and drops it before the call returns, and host-to-guest
    /// calls do not nest.
    #[inline]
    pub unsafe fn take(size: u32) -> Payload {
        let size = size as usize;
        if size > BUFFER.capacity() {
            // SAFETY: Guaranteed by caller.
            return unsafe { Self::take_slow(size) };
        }
        Payload { base: BUFFER.base(), size, own_block: false }
    }

    // Slow path when the payload does not fit in the current buffer.
    //
    // # Safety
    // As `take()`.
    unsafe fn take_slow(size: usize) -> Payload {
        // Pass capacity 0 for oversized payloads so the host keeps its existing
        // buffer; otherwise grow the shared buffer and register the new one.
        let own_block = size > BUFFER.max_capacity();
        let (base, capacity) = if own_block {
            (new_block(size), 0)
        } else {
            // SAFETY: Guaranteed by caller.
            unsafe { BUFFER.grow(size) };
            (BUFFER.base(), BUFFER.capacity())
        };
        // SAFETY: `base` is 8-byte aligned and valid for `size` (and
        // `capacity`) bytes. When `capacity > 0`, the block stays alive until
        // replaced by a subsequent `grow()` + `take()`.
        let taken =
            unsafe { runtime_raw::cobalt_runtime_take(base as u32, size as u32, capacity as u32) };
        assert!(taken != 0, "cobalt_runtime.take failed");
        Payload { base, size, own_block }
    }

    /// Returns a reference to the payload header `H` at offset 0.
    ///
    /// # Panics
    /// Panics if the payload is smaller than `H`.
    ///
    /// # Safety
    /// `H` must match the header layout written by the host for this call. Any
    /// borrowed lifetimes in `H` are unbound, so the caller must ensure nothing
    /// retains references from `H` beyond this `Payload`'s lifetime.
    #[inline]
    pub unsafe fn header<H>(&self) -> &H {
        const { assert!(align_of::<H>() <= 8 && size_of::<H>() > 0) };
        if size_of::<H>() > self.size {
            panic_short_payload();
        }
        // SAFETY: Guaranteed by caller. `base` is not null: `size` is not 0
        // here, and a payload that is not empty is in an allocated block.
        unsafe { &*(self.base as *const H) }
    }
}

impl Drop for Payload {
    // Inline so the common buffered path (`own_block == false`) is a single
    // check.
    #[inline(always)]
    fn drop(&mut self) {
        if self.own_block {
            // SAFETY: `base` came from `new_block(size)` and is freed once.
            unsafe { free_block(self.base, self.size) };
        }
    }
}
