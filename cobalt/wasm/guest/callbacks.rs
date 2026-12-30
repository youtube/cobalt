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

//! Guest callback table indexed by callback ID.
//!
//! Each ID packs a 16-bit slot index (low bits) and a non-zero 16-bit
//! generation (high bits), so valid IDs are never 0. A single module-wide table
//! holds all callbacks regardless of signature, ensuring IDs are unique across
//! all registries. Each slot stores the callback function and its signature
//! registry's tag.

use alloc::boxed::Box;
use alloc::vec::Vec;
use core::cell::{Cell, UnsafeCell};
use core::marker::PhantomData;
use core::ptr::null_mut;

type Function<A, R> = Box<dyn FnMut(A) -> R>;

// One 8-byte slot in the callback table.
#[derive(Clone, Copy)]
struct Slot {
    // Packs the signature tag (high 16 bits; 0 if free or retired) and
    // generation (low 16 bits; 1..=65535, or 0 if retired). Combining both lets
    // lookup validate slot reuse and signature match in a single comparison.
    key: u32,
    // Raw `Box<Function<A, R>>` pointer for this slot's registry, or null if
    // free. Double-boxing keeps slots uniformly sized across all signatures.
    function: *mut (),
}

// Packs `generation` and `tag` into a slot key (`tag == 0` for free slots).
const fn key(generation: u16, tag: u16) -> u32 {
    (tag as u32) << 16 | generation as u32
}

struct Slots {
    slots: Vec<Slot>,
    // Indices of free slots available for reuse. A retired slot is not free.
    free: Vec<u16>,
}

struct Table {
    slots: UnsafeCell<Slots>,
    // Pointer to the currently executing callback, or null. Callbacks do not
    // nest: it is set for the whole call, so a nested `run()` panics.
    running: Cell<*mut ()>,
    // True if the running callback unregistered itself: `run()` drops it once
    // the call returns.
    drop_running: Cell<bool>,
}
// SAFETY: Guest modules are single-threaded (no shared memory).
unsafe impl Sync for Table {}
static TABLE: Table = Table {
    slots: UnsafeCell::new(Slots { slots: Vec::new(), free: Vec::new() }),
    running: Cell::new(null_mut()),
    drop_running: Cell::new(false),
};

impl Table {
    // Returns mutable access to the slot table. None of the Table methods
    // invoke user code or re-enter each other, so references never overlap.
    #[allow(clippy::mut_from_ref)]
    fn slots(&self) -> &mut Slots {
        // SAFETY: Single-threaded guest; callers never overlap borrows.
        unsafe { &mut *self.slots.get() }
    }

    // Allocates a slot for `function` under `tag` and returns its callback ID.
    fn take(&self, tag: u16, function: *mut ()) -> u32 {
        let table = self.slots();
        let index = match table.free.pop() {
            Some(index) => index,
            None => {
                // Slot indices are 16-bit.
                assert!(table.slots.len() <= u16::MAX as usize, "out of callback ids");
                table.slots.push(Slot { key: key(1, 0), function: null_mut() });
                (table.slots.len() - 1) as u16
            }
        };
        let slot = &mut table.slots[index as usize];
        // Free slots store their next generation in the low 16 bits of `key`.
        let generation = slot.key as u16;
        slot.key = key(generation, tag);
        slot.function = function;
        (generation as u32) << 16 | index as u32
    }

    // Looks up `id` in the registry with non-zero `tag`. Returns None if the
    // slot does not exist, is free, or mismatches generation or tag.
    #[inline]
    fn find(&self, id: u32, tag: u16) -> Option<*mut ()> {
        let slot = self.slots().slots.get((id & 0xFFFF) as usize)?;
        if slot.key != key((id >> 16) as u16, tag) {
            return None;
        }
        Some(slot.function)
    }

    // Unregisters `id` if it matches `tag`, freeing the slot and bumping its
    // generation to invalidate stale IDs. A slot that has used its last
    // generation is retired instead of freed, so no ID is ever given twice.
    fn release(&self, id: u32, tag: u16) -> Option<*mut ()> {
        let table = self.slots();
        let index = (id & 0xFFFF) as u16;
        let generation = (id >> 16) as u16;
        let slot = table.slots.get_mut(index as usize)?;
        if slot.key != key(generation, tag) {
            return None;
        }
        let function = slot.function;
        slot.function = null_mut();
        if generation == u16::MAX {
            slot.key = key(0, 0);
        } else {
            slot.key = key(generation + 1, 0);
            table.free.push(index);
        }
        Some(function)
    }
}

// Out of line, so that every signature of `run()` shares one copy of the
// panic.
#[cold]
#[inline(never)]
fn panic_nested_run() -> ! {
    panic!("a callback runs inside another one");
}

/// Registry of active callbacks for a single signature.
///
/// `A` is the tuple of Wasm parameters after the callback ID, and `R` is the
/// return type. Generated `runtime` code defines one `Registry` with a unique
/// non-zero tag per signature; all registries share the module-wide table.
pub struct Registry<A, R> {
    // Unique non-zero tag identifying this signature.
    tag: u16,
    types: PhantomData<fn(A) -> R>,
}

impl<A, R: Default> Registry<A, R> {
    /// Creates a registry with signature `tag`.
    ///
    /// # Safety
    /// `tag` must be non-zero (0 marks free slots) and unique across all
    /// registries in the guest module, since it determines how slot pointers
    /// are cast back to `Function<A, R>`.
    pub const unsafe fn new(tag: u16) -> Registry<A, R> {
        Registry { tag, types: PhantomData }
    }

    /// Registers `callback` and returns a non-zero ID that no other callback
    /// has or had: an ID is never reused.
    ///
    /// # Panics
    /// Panics if no slot is left: each of the 65,536 slots is in use or
    /// retired. A slot is retired after 65,535 callbacks.
    pub fn register(&self, callback: impl FnMut(A) -> R + 'static) -> u32 {
        self.register_function(Box::new(callback))
    }

    // Monomorphic helper to avoid duplicating registration code per closure
    // type.
    fn register_function(&self, function: Function<A, R>) -> u32 {
        // Double-box into a thin pointer so all slots have the same size.
        let function: *mut Function<A, R> = Box::into_raw(Box::new(function));
        TABLE.take(self.tag, function as *mut ())
    }

    /// Unregisters `id`. Drops the callback immediately, or after it returns if
    /// it is currently executing.
    pub fn unregister(&self, id: u32) {
        let Some(function) = TABLE.release(id, self.tag) else { return };
        if TABLE.running.get() == function {
            // Defer drop until `run()` finishes. `running` stays set.
            TABLE.drop_running.set(true);
            return;
        }
        // SAFETY: `tag` matched, so `function` was created by this registry's
        // `register_function()` and ownership was transferred out of the slot.
        // No table borrow is held while dropping, so Drop may modify
        // registries.
        drop(unsafe { Box::from_raw(function as *mut Function<A, R>) });
    }

    /// Invokes callback `id` with `args`, or returns `R::default()` if `id` is
    /// not registered in this registry.
    ///
    /// # Panics
    /// Panics if `id` is registered and a callback is already running.
    #[inline]
    pub fn run(&self, id: u32, args: A) -> R {
        let Some(function) = TABLE.find(id, self.tag) else { return R::default() };
        // Host-to-guest calls must not nest: a nested call would corrupt
        // `running` and could free an active callback, so it panics in every
        // build.
        if !TABLE.running.get().is_null() {
            panic_nested_run();
        }
        TABLE.running.set(function);
        let function = function as *mut Function<A, R>;
        // SAFETY: `tag` matched, so `function` is a valid `Function<A, R>` from
        // this registry. It stays alive until the call returns because
        // `unregister()` defers dropping the running callback. No table borrow
        // is held, so the callback may freely register or unregister callbacks.
        let result = unsafe { (*function)(args) };
        TABLE.running.set(null_mut());
        if TABLE.drop_running.replace(false) {
            // Unregistered while running; finish dropping it now.
            // SAFETY: Same ownership guarantee as `unregister()`.
            drop(unsafe { Box::from_raw(function) });
        }
        result
    }
}
