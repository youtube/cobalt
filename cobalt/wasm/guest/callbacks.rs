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

//! Support code. The callbacks of the guest that are in use, by id
//! (cobalt/wasm/cobalt_wasm_idl_spec.md).
//!
//! A callback id has two parts: in its low 16 bits the index of a *slot*, and
//! in its high 16 bits the slot's *generation*. A generation is never 0, so
//! no id is 0 (R13.2). One table of slots serves the whole module, so no two
//! callbacks in use have the same id, whatever their types (R13.3). A slot
//! holds the callback's function, and the *tag* of the callback's signature.
//! Each signature has a registry, which has the tag and knows the type of the
//! functions.

use alloc::boxed::Box;
use alloc::vec::Vec;
use core::cell::{Cell, UnsafeCell};
use core::marker::PhantomData;
use core::ptr::null_mut;

// A callback's function, as a registry of `A` and `R` has it.
type Function<A, R> = Box<dyn FnMut(A) -> R>;

// One slot of the table: 8 bytes.
#[derive(Clone, Copy)]
struct Slot {
    // Two values in one word, so that one compare tells whether an id is that
    // of the callback in the slot, and of which signature the callback is.
    //
    // In the low 16 bits, the generation of the callback that is in the slot
    // or, if the slot is free, of the next one. It goes from 1 to 65,535, and
    // then starts at 1 again. The id of an earlier use of the slot has
    // another generation, and finds nothing, until the slot has been used
    // 65,534 more times: its use after those has the same generation again.
    //
    // In the high 16 bits, the tag of the registry that the callback is of.
    // 0: the slot is free.
    key: u32,
    // The callback's function: a `Box<Function<A, R>>` as a raw pointer,
    // where `A` and `R` are those of the registry. A slot has the same size
    // for every signature that way. Null if the slot is free.
    function: *mut (),
}

// The key of a slot whose callback has `generation` and is of the registry
// that has `tag`. With a tag of 0, the key of a free slot whose next callback
// has `generation`.
const fn key(generation: u16, tag: u16) -> u32 {
    (tag as u32) << 16 | generation as u32
}

// The generation after `generation`.
fn next_generation(generation: u16) -> u16 {
    if generation == u16::MAX {
        1
    } else {
        generation + 1
    }
}

// The table of slots.
struct Slots {
    slots: Vec<Slot>,
    // The indexes of the slots that are free.
    free: Vec<u16>,
}

struct Table {
    slots: UnsafeCell<Slots>,
    // The function of the callback that runs, or null. One callback runs at a
    // time (R7.15). If that callback is unregistered while it runs, this is
    // set to null, and run() drops the function when the call has returned.
    running: Cell<*mut ()>,
}
// SAFETY: a guest module has one thread (R14.1: its memory is not shared).
unsafe impl Sync for Table {}
static TABLE: Table = Table {
    slots: UnsafeCell::new(Slots { slots: Vec::new(), free: Vec::new() }),
    running: Cell::new(null_mut()),
};

impl Table {
    // The slots, for one of the functions below. None of them calls code of
    // the app, or another of them, so there is one reference at a time.
    #[allow(clippy::mut_from_ref)]
    fn slots(&self) -> &mut Slots {
        // SAFETY: see above, and a guest module has one thread.
        unsafe { &mut *self.slots.get() }
    }

    // Takes a slot for `function`, a callback of the registry that has `tag`,
    // and returns the callback's id.
    fn take(&self, tag: u16, function: *mut ()) -> u32 {
        let table = self.slots();
        let index = match table.free.pop() {
            Some(index) => index,
            None => {
                // An index has 16 bits.
                assert!(table.slots.len() <= u16::MAX as usize, "out of callback ids");
                table.slots.push(Slot { key: key(1, 0), function: null_mut() });
                (table.slots.len() - 1) as u16
            }
        };
        let slot = &mut table.slots[index as usize];
        // The slot is free: its key is its generation.
        let generation = slot.key as u16;
        slot.key = key(generation, tag);
        slot.function = function;
        (generation as u32) << 16 | index as u32
    }

    // The function of the callback `id`, if the id is in use and is one of
    // the registry that has `tag`. The tag is not 0.
    #[inline]
    fn find(&self, id: u32, tag: u16) -> Option<*mut ()> {
        // No such slot: the id was never given.
        let slot = self.slots().slots.get((id & 0xFFFF) as usize)?;
        // Another generation: the id is of another use of the slot. Another
        // tag: the slot is free, or the callback has another signature.
        if slot.key != key((id >> 16) as u16, tag) {
            return None;
        }
        Some(slot.function)
    }

    // Like `find`, and the slot is free afterwards.
    fn release(&self, id: u32, tag: u16) -> Option<*mut ()> {
        let table = self.slots();
        let index = (id & 0xFFFF) as u16;
        let generation = (id >> 16) as u16;
        let slot = table.slots.get_mut(index as usize)?;
        if slot.key != key(generation, tag) {
            return None;
        }
        let function = slot.function;
        // The slot is free, and its next callback has another id.
        slot.key = key(next_generation(generation), 0);
        slot.function = null_mut();
        table.free.push(index);
        Some(function)
    }
}

/// The callbacks of one signature (R13.5) that are in use. `A` is a tuple of
/// the Wasm parameters that the signature's run function has after the id,
/// and `R` is its result. The generated code of `runtime` has one registry
/// for each signature, and gives each a tag of its own. The functions are in
/// the one table of the module: a slot says by the tag that its function has
/// the registry's type.
pub struct Registry<A, R> {
    // The tag of the signature. It is not 0.
    tag: u16,
    types: PhantomData<fn(A) -> R>,
}

impl<A, R: Default> Registry<A, R> {
    /// The registry of the signature that has `tag`.
    ///
    /// # Safety
    /// `tag` is not 0: that is the tag of a free slot. And no other registry
    /// of the guest module has `tag`, whatever its types: the tag of a slot
    /// is what says which type the slot's function has.
    pub const unsafe fn new(tag: u16) -> Registry<A, R> {
        Registry { tag, types: PhantomData }
    }

    /// Takes `callback` into use and returns its id. The id is not 0 (R13.2),
    /// and no other callback in use has it, in any registry (R13.3). An id is
    /// given again only after its slot has been used 65,534 more times.
    pub fn register(&self, callback: impl FnMut(A) -> R + 'static) -> u32 {
        self.register_function(Box::new(callback))
    }

    // The work of `register`. It is not generic over the closure, so it is
    // compiled once for a registry, and not once for each closure.
    fn register_function(&self, function: Function<A, R>) -> u32 {
        // In a box of its own: the pointer to it has one word, whatever the
        // closure is.
        let function: *mut Function<A, R> = Box::into_raw(Box::new(function));
        TABLE.take(self.tag, function as *mut ())
    }

    /// The callback `id` is no longer in use. Its function is dropped now,
    /// or, if it is running, when its call ends.
    pub fn unregister(&self, id: u32) {
        let Some(function) = TABLE.release(id, self.tag) else { return };
        if TABLE.running.get() == function {
            // It runs: run() drops it.
            TABLE.running.set(null_mut());
            return;
        }
        // SAFETY: the slot had the tag of this registry, so the pointer came
        // from register_function() of this registry (the condition of new()),
        // and the slot gave it up. Dropping a function can drop other
        // callbacks: no reference to the table is held here.
        drop(unsafe { Box::from_raw(function as *mut Function<A, R>) });
    }

    /// Runs the callback `id` with `args`, and returns its result. If the id
    /// is not in use in this registry, does nothing and returns the zero
    /// value (R13.8).
    #[inline]
    pub fn run(&self, id: u32, args: A) -> R {
        let Some(function) = TABLE.find(id, self.tag) else { return R::default() };
        // One call from host to guest at a time (R7.15): no callback runs.
        // Only a build with debug assertions checks it. In another build, a
        // host that breaks the rule makes this function free a callback that
        // is still in use.
        debug_assert!(TABLE.running.get().is_null(), "a callback runs inside another one");
        TABLE.running.set(function);
        let function = function as *mut Function<A, R>;
        // SAFETY: the slot has the tag of this registry, so the pointer came
        // from register_function() of this registry (the condition of new()).
        // The function lives until the call has returned: unregister() leaves
        // it to this function. No reference to the table is held, so the
        // callback can register and unregister callbacks, itself included.
        let result = unsafe { (*function)(args) };
        if TABLE.running.replace(null_mut()).is_null() {
            // The callback was unregistered while it ran.
            // SAFETY: as in unregister().
            drop(unsafe { Box::from_raw(function) });
        }
        result
    }
}
