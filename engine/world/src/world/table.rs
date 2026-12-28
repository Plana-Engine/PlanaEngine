//! Boxes found by the type of what is in them, and handed out one by one while a system runs.

use std::any::TypeId;

use rustc_hash::FxHashMap;

/// What an item is found by.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum ItemId {
    Rust(TypeId),
    /// A type that a script defined, by its name.
    Script(&'static str),
}
impl ItemId {
    pub fn of<T: 'static>() -> Self {
        Self::Rust(TypeId::of::<T>())
    }
}

pub(crate) struct Table<A: ?Sized> {
    places: FxHashMap<ItemId, usize>,
    items: Vec<Option<Box<A>>>,
}

impl<A: ?Sized> Default for Table<A> {
    fn default() -> Self {
        Self {
            places: FxHashMap::default(),
            items: Vec::new(),
        }
    }
}

impl<A: ?Sized> Table<A> {
    /// Keeps its place for as long as the table lives, also when the item is taken out.
    pub fn insert(&mut self, id: ItemId, item: Box<A>) -> usize {
        let place = *self.places.entry(id).or_insert_with(|| {
            self.items.push(None);
            self.items.len() - 1
        });
        self.items[place] = Some(item);
        place
    }
    pub fn place(&self, id: ItemId) -> Option<usize> {
        self.places.get(&id).copied()
    }
    pub fn get(&self, id: ItemId) -> Option<&A> {
        self.items[self.place(id)?].as_deref()
    }
    pub fn get_mut(&mut self, id: ItemId) -> Option<&mut A> {
        let place = self.place(id)?;
        self.items[place].as_deref_mut()
    }
    pub fn remove(&mut self, id: ItemId) {
        if let Some(place) = self.place(id) {
            self.items[place] = None;
        }
    }
    pub fn at(&self, place: usize) -> &A {
        self.items[place]
            .as_deref()
            .expect("an item that is never taken out")
    }
    pub fn at_mut(&mut self, place: usize) -> &mut A {
        self.items[place]
            .as_deref_mut()
            .expect("an item that is never taken out")
    }
    pub fn iter(&self) -> impl Iterator<Item = &A> {
        self.items.iter().flatten().map(|item| &**item)
    }
    pub fn iter_mut(&mut self) -> impl Iterator<Item = &mut A> {
        self.items.iter_mut().flatten().map(|item| &mut **item)
    }
    pub fn ids(&self) -> impl Iterator<Item = (ItemId, usize)> {
        self.places.iter().map(|(&id, &place)| (id, place))
    }
    pub fn len(&self) -> usize {
        self.items.iter().flatten().count()
    }

    pub fn loan(&mut self) -> Loans<'_, A> {
        let slots = self
            .items
            .iter_mut()
            .map(|item| item.as_deref_mut().map_or(Slot::Missing, Slot::Free))
            .collect();
        Loans {
            places: &self.places,
            slots,
        }
    }
}

enum Slot<'w, A: ?Sized> {
    Missing,
    Free(&'w mut A),
    Shared(&'w A),
    Taken,
}

/// The items of a table, each lent once to write or any number of times to read.
pub(crate) struct Loans<'w, A: ?Sized> {
    places: &'w FxHashMap<ItemId, usize>,
    slots: Vec<Slot<'w, A>>,
}

impl<'w, A: ?Sized> Loans<'w, A> {
    pub fn read(&mut self, id: ItemId, name: &str) -> Option<&'w A> {
        let slot = &mut self.slots[*self.places.get(&id)?];
        let shared = match std::mem::replace(slot, Slot::Taken) {
            Slot::Missing => {
                *slot = Slot::Missing;
                return None;
            }
            Slot::Free(item) => &*item,
            Slot::Shared(item) => item,
            Slot::Taken => panic!("{name} is read while it is lent out to be written"),
        };
        *slot = Slot::Shared(shared);
        Some(shared)
    }

    pub fn write(&mut self, id: ItemId, name: &str) -> Option<&'w mut A> {
        let slot = &mut self.slots[*self.places.get(&id)?];
        match std::mem::replace(slot, Slot::Taken) {
            Slot::Missing => {
                *slot = Slot::Missing;
                None
            }
            Slot::Free(item) => Some(item),
            Slot::Shared(_) | Slot::Taken => {
                panic!("{name} is lent out to be written while something else uses it")
            }
        }
    }
}
