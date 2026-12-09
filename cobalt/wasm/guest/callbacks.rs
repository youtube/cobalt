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

//! Support code. The callbacks of the guest that are in use (13.2), by id.
//!
//! A callback id has two parts: in its low 16 bits the index of a *slot*, and
//! in its high 16 bits the slot's *generation*. A generation is never 0, so
//! no id is 0 (R13.2). One table of slots serves the whole module, so no two
//! callbacks in use have the same id, whatever their types (R13.3). Each
//! signature has a registry of its own, which holds the functions. A slot
//! says which registry its callback is in, and where the registry has it.

use alloc::rc::Rc;
use alloc::vec::Vec;
use core::cell::{Cell, RefCell};

// One slot of the table: 8 bytes.
#[derive(Clone, Copy)]
struct Slot {
    // The generation of the callback that is in the slot or, if the slot is
    // free, of the next one. It goes from 1 to 65,535, and then starts at 1
    // again. The id of an earlier use of the slot has another generation, and
    // finds nothing, until the slot has been used 65,534 more times: its use
    // after those has the same generation again.
    generation: u16,
    // The id of the registry that the callback is in. 0: the slot is free.
    registry: u16,
    // Where that registry has the callback. The registry gives this value
    // when it takes the slot, and gets it back when it asks for the id.
    place: u32,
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
    // How many registries have an id.
    registries: u16,
}
// A guest module has one thread, so a plain cell is enough.
struct SlotsCell {
    table: RefCell<Slots>,
}
// SAFETY: a guest module has one thread (R14.1: its memory is not shared).
unsafe impl Sync for SlotsCell {}
static SLOTS: SlotsCell =
    SlotsCell { table: RefCell::new(Slots { slots: Vec::new(), free: Vec::new(), registries: 0 }) };

impl SlotsCell {
    // The id of a registry that has none yet. It is not 0.
    fn new_registry(&self) -> u16 {
        let mut table = self.table.borrow_mut();
        assert!(table.registries < u16::MAX, "too many callback registries");
        table.registries += 1;
        table.registries
    }

    // Takes a slot for a callback that `registry` has at `place`, and returns
    // the callback's id.
    fn take(&self, registry: u16, place: u32) -> u32 {
        let mut table = self.table.borrow_mut();
        let index = match table.free.pop() {
            Some(index) => index,
            None => {
                // An index has 16 bits.
                assert!(table.slots.len() <= u16::MAX as usize, "out of callback ids");
                table.slots.push(Slot { generation: 1, registry: 0, place: 0 });
                (table.slots.len() - 1) as u16
            }
        };
        let slot = &mut table.slots[index as usize];
        slot.registry = registry;
        slot.place = place;
        (slot.generation as u32) << 16 | index as u32
    }

    // Where `registry` has the callback `id`, if the id is in use and is one
    // of that registry.
    fn find(&self, id: u32, registry: u16) -> Option<u32> {
        // A registry that has no id yet has no callbacks.
        if registry == 0 {
            return None;
        }
        let table = self.table.borrow();
        // No such slot: the id was never given.
        let slot = table.slots.get((id & 0xFFFF) as usize)?;
        // Another generation: the id is of another use of the slot.
        if slot.generation != (id >> 16) as u16 {
            return None;
        }
        // Free, or the callback of another registry.
        if slot.registry != registry {
            return None;
        }
        Some(slot.place)
    }

    // Like `find`, and the slot is free afterwards.
    fn release(&self, id: u32, registry: u16) -> Option<u32> {
        // A registry that has no id yet has no callbacks.
        if registry == 0 {
            return None;
        }
        let mut table = self.table.borrow_mut();
        // No such slot: the id was never given.
        let index = (id & 0xFFFF) as u16;
        let slot = table.slots.get_mut(index as usize)?;
        // Another generation: the id is of another use of the slot.
        if slot.generation != (id >> 16) as u16 {
            return None;
        }
        // Free, or the callback of another registry.
        if slot.registry != registry {
            return None;
        }
        let place = slot.place;
        // The slot is free, and its next callback has another id.
        slot.registry = 0;
        slot.generation = next_generation(slot.generation);
        table.free.push(index);
        Some(place)
    }
}

// A callback's function. Shared, so that a callback can be taken out of use
// while it runs.
type Function<A, R> = Rc<RefCell<dyn FnMut(A) -> R>>;

// The functions of one registry.
struct Functions<A, R> {
    // `None`: the place is free.
    functions: Vec<Option<Function<A, R>>>,
    // The places in `functions` that are free.
    free: Vec<u32>,
}

/// The callbacks of one signature (R13.5) that are in use. `A` is a tuple of
/// the Wasm parameters that the signature's run function has after the id,
/// and `R` is its result. The generated code of `runtime` has one registry
/// for each signature.
pub struct Registry<A, R> {
    // The id of this registry, which a slot of one of its callbacks holds.
    // 0 until the first callback is registered.
    id: Cell<u16>,
    callbacks: RefCell<Functions<A, R>>,
}

// SAFETY: a guest module has one thread.
unsafe impl<A, R> Sync for Registry<A, R> {}

impl<A, R: Default> Registry<A, R> {
    pub const fn new() -> Registry<A, R> {
        Registry {
            id: Cell::new(0),
            callbacks: RefCell::new(Functions { functions: Vec::new(), free: Vec::new() }),
        }
    }

    /// Takes `callback` into use and returns its id. The id is not 0 (R13.2),
    /// and no other callback in use has it, in any registry (R13.3). An id is
    /// given again only after its slot has been used 65,534 more times.
    pub fn register(&self, callback: impl FnMut(A) -> R + 'static) -> u32 {
        self.register_function(Rc::new(RefCell::new(callback)))
    }

    // The work of `register`. It is not generic over the closure, so it is
    // compiled once for a registry, and not once for each closure.
    fn register_function(&self, function: Function<A, R>) -> u32 {
        if self.id.get() == 0 {
            self.id.set(SLOTS.new_registry());
        }
        let mut callbacks = self.callbacks.borrow_mut();
        let place = match callbacks.free.pop() {
            Some(place) => {
                callbacks.functions[place as usize] = Some(function);
                place
            }
            None => {
                callbacks.functions.push(Some(function));
                (callbacks.functions.len() - 1) as u32
            }
        };
        SLOTS.take(self.id.get(), place)
    }

    /// The callback `id` is no longer in use. Its function is dropped now,
    /// or, if it is running, when its call ends.
    pub fn unregister(&self, id: u32) {
        let Some(place) = SLOTS.release(id, self.id.get()) else { return };
        let function = {
            let mut callbacks = self.callbacks.borrow_mut();
            callbacks.free.push(place);
            callbacks.functions[place as usize].take()
        };
        // Dropped here, when the registry is no longer borrowed: dropping a
        // function can drop other callbacks.
        drop(function);
    }

    /// Runs the callback `id` with `args`, and returns its result. If the id
    /// is not in use in this registry, does nothing and returns the zero
    /// value (R13.8).
    pub fn run(&self, id: u32, args: A) -> R {
        // The registry is not borrowed while the callback runs: the callback
        // can register and unregister callbacks, itself included.
        let function = match SLOTS.find(id, self.id.get()) {
            Some(place) => self.callbacks.borrow().functions[place as usize].clone(),
            None => None,
        };
        match function {
            Some(function) => (function.borrow_mut())(args),
            None => R::default(),
        }
    }
}

impl<A, R: Default> Default for Registry<A, R> {
    fn default() -> Registry<A, R> {
        Registry::new()
    }
}
