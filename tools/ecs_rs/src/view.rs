//! What a system or a query sees of a component: `Comp<T>` to read, `CompMut<T>` to write.

use std::cell::Cell;
use std::marker::PhantomData;

use crate::entity::EntityId;
use crate::pool::{Component, Members, Pool};

/// All components of one type, to read.
pub struct Comp<'w, T> {
    pool: Option<(&'w Members, &'w [T])>,
    revision: u64,
    visited: &'w Cell<u64>,
}

impl<T> Clone for Comp<'_, T> {
    fn clone(&self) -> Self {
        *self
    }
}
impl<T> Copy for Comp<'_, T> {}

impl<'w, T: Component> Comp<'w, T> {
    pub(crate) fn new(pool: Option<&'w Pool<T>>, visited: &'w Cell<u64>) -> Self {
        Self { pool: pool.map(Pool::view), revision: pool.map_or(0, Pool::revision), visited }
    }
    /// Goes on with every added, removed or (for a component written by value) changed one.
    pub fn revision(&self) -> u64 {
        self.revision
    }
    pub fn get(&self, entity: EntityId) -> Option<&'w T> {
        let (members, values) = self.pool?;
        members.place_of(entity).map(|place| &values[place])
    }
    pub fn contains(&self, entity: EntityId) -> bool {
        self.get(entity).is_some()
    }
    pub fn is_empty(&self) -> bool {
        self.pool.is_none_or(|(_, values)| values.is_empty())
    }
    /// Every entity that has it, by index.
    pub fn iter(self) -> impl Iterator<Item = (EntityId, &'w T)> {
        let entities = self.pool.map_or(&[][..], |(members, _)| members.ordered());
        entities.iter().filter_map(move |&entity| {
            self.visited.set(self.visited.get() + 1);
            Some((entity, self.get(entity)?))
        })
    }
}

/// All components of one type, to write.
pub struct CompMut<'w, T> {
    pool: Option<(&'w Members, &'w mut [T], &'w Cell<u64>)>,
    visited: &'w Cell<u64>,
}

impl<'w, T: Component> CompMut<'w, T> {
    pub(crate) fn new(pool: Option<&'w mut Pool<T>>, visited: &'w Cell<u64>) -> Self {
        Self { pool: pool.map(Pool::view_mut), visited }
    }
    pub fn get(&self, entity: EntityId) -> Option<&T> {
        let (members, values, _) = self.pool.as_ref()?;
        members.place_of(entity).map(|place| &values[place])
    }
    pub fn get_mut(&mut self, entity: EntityId) -> Option<T::Write<'_>> {
        let (members, values, changes) = self.pool.as_mut()?;
        Some(T::write(&mut values[members.place_of(entity)?], changes))
    }
    pub fn contains(&self, entity: EntityId) -> bool {
        self.get(entity).is_some()
    }
}

/// What `each` hands to its function; a type of its own because an item borrows for one step only.
pub trait ItemOf {
    type Item<'a>;
}
pub struct Read<T>(PhantomData<T>);
pub struct Write<T>(PhantomData<T>);
impl<T: Component> ItemOf for Read<T> {
    type Item<'a> = &'a T;
}
impl<T: Component> ItemOf for Write<T> {
    type Item<'a> = T::Write<'a>;
}

/// `Comp`, `&mut CompMut`, or a tuple of them.
pub trait Join<'w> {
    type Kind: ItemOf;
    /// The members of the smallest pool; `None` when a pool is not there, so that nothing matches.
    fn smallest(&self) -> Option<&'w Members>;
    fn visited(&self) -> &'w Cell<u64>;
    fn item(&mut self, entity: EntityId) -> Option<<Self::Kind as ItemOf>::Item<'_>>;
}

impl<'w, T: Component> Join<'w> for Comp<'w, T> {
    type Kind = Read<T>;
    fn smallest(&self) -> Option<&'w Members> {
        self.pool.map(|(members, _)| members)
    }
    fn visited(&self) -> &'w Cell<u64> {
        self.visited
    }
    fn item(&mut self, entity: EntityId) -> Option<&T> {
        self.get(entity)
    }
}

impl<'w, 'c: 'w, T: Component> Join<'w> for &'w mut CompMut<'c, T> {
    type Kind = Write<T>;
    fn smallest(&self) -> Option<&'w Members> {
        self.pool.as_ref().map(|(members, ..)| *members)
    }
    fn visited(&self) -> &'w Cell<u64> {
        self.visited
    }
    fn item(&mut self, entity: EntityId) -> Option<T::Write<'_>> {
        self.get_mut(entity)
    }
}

macro_rules! join_tuple {
    ($first:ident $($rest:ident)*) => {
        #[allow(non_snake_case)]
        impl<$first: ItemOf, $($rest: ItemOf),*> ItemOf for ($first, $($rest,)*) {
            type Item<'a> = ($first::Item<'a>, $($rest::Item<'a>,)*);
        }
        #[allow(non_snake_case)]
        impl<'w, $first: Join<'w>, $($rest: Join<'w>),*> Join<'w> for ($first, $($rest,)*) {
            type Kind = ($first::Kind, $($rest::Kind,)*);
            fn smallest(&self) -> Option<&'w Members> {
                let ($first, $($rest,)*) = self;
                let smallest = $first.smallest()?;
                $(let smallest = {
                    let other = $rest.smallest()?;
                    if other.dense().len() < smallest.dense().len() { other } else { smallest }
                };)*
                Some(smallest)
            }
            fn visited(&self) -> &'w Cell<u64> {
                self.0.visited()
            }
            fn item(&mut self, entity: EntityId) -> Option<<Self::Kind as ItemOf>::Item<'_>> {
                let ($first, $($rest,)*) = self;
                Some(($first.item(entity)?, $($rest.item(entity)?,)*))
            }
        }
    };
}
join_tuple!(A);
join_tuple!(A B);
join_tuple!(A B C);
join_tuple!(A B C D);
join_tuple!(A B C D E);
join_tuple!(A B C D E F);

/// Calls `visit` for every entity that has all of the components, by index.
pub fn each<'w, J: Join<'w>>(
    mut joined: J,
    mut visit: impl for<'a> FnMut(EntityId, <J::Kind as ItemOf>::Item<'a>),
) {
    let visited = joined.visited();
    for &entity in joined.smallest().map_or(&[][..], Members::ordered) {
        visited.set(visited.get() + 1);
        if let Some(item) = joined.item(entity) {
            visit(entity, item);
        }
    }
}

/// The first entity, by index, that has all of the components and that `matches` accepts.
pub fn find<'w, J: Join<'w>>(
    mut joined: J,
    mut matches: impl for<'a> FnMut(EntityId, <J::Kind as ItemOf>::Item<'a>) -> bool,
) -> Option<EntityId> {
    let visited = joined.visited();
    let candidates = joined.smallest().map_or(&[][..], Members::ordered);
    candidates.iter().copied().find(|&entity| {
        visited.set(visited.get() + 1);
        joined.item(entity).is_some_and(|item| matches(entity, item))
    })
}
