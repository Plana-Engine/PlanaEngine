//! `Query<(&Door, &mut Transform)>`: every entity that has all of the components, and what it has.
//!
//! An item is `&T`, `&mut T`, `Option` of either, `EntityId`, or a tuple of items. A second parameter filters:
//! `Query<&Door, With<Locked>>`, `Without<Locked>`, or a tuple of filters.

use std::any::{Any, TypeId};
use std::cell::Cell;
use std::marker::PhantomData;

use crate::entity::EntityId;
use crate::pool::{Component, GameReadable, Members, OpenedBy, Pool};
use crate::system::{Access, Accessed};
use crate::world::params::{SystemParam, WorldParts};
use crate::world::{Entities, World};

/// The entities that can match.
#[derive(Clone, Copy)]
pub enum Candidates<'w> {
    All,
    Of(&'w Members),
    None,
}

impl<'w> Candidates<'w> {
    fn and(self, other: Self) -> Self {
        match (self, other) {
            (Self::None, _) | (_, Self::None) => Self::None,
            (Self::All, only) | (only, Self::All) => only,
            (Self::Of(first), Self::Of(second)) => {
                Self::Of(if second.dense().len() < first.dense().len() {
                    second
                } else {
                    first
                })
            }
        }
    }
    fn list(self, entities: &Entities) -> CandidateIter<'w> {
        match self {
            Self::All => CandidateIter::Owned(entities.all().into_iter()),
            Self::Of(members) => CandidateIter::Members(members.ordered().iter()),
            Self::None => CandidateIter::Members([].iter()),
        }
    }
}

enum CandidateIter<'w> {
    Members(std::slice::Iter<'w, EntityId>),
    Owned(std::vec::IntoIter<EntityId>),
}

impl Iterator for CandidateIter<'_> {
    type Item = EntityId;
    fn next(&mut self) -> Option<EntityId> {
        match self {
            Self::Members(entities) => entities.next().copied(),
            Self::Owned(entities) => entities.next(),
        }
    }
}

/// What a query gives for each entity.
///
/// # Safety
/// `item` gives nothing that overlaps with an item of another entity, and `take` holds what it gives for `'w` alone.
#[diagnostic::on_unimplemented(
    message = "`{Self}` cannot be asked for in a Query",
    note = "ask for `&T`, `&mut T`, `Option<&T>`, `EntityId` or a tuple of them"
)]
pub unsafe trait QueryData {
    type Fetch<'w>: Clone;
    type Item<'a>;
    /// The same to read only.
    type Shared<'a>;
    fn declare(access: &mut Access);
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w>;
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a>;
    fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w>;
    /// Goes on with every added, removed or (for a component written by value) changed component that is read.
    fn revision(fetch: &Self::Fetch<'_>) -> u64;
    /// # Safety
    /// Nothing else holds an item of this entity.
    unsafe fn item<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Item<'a>>;
    /// # Safety
    /// Nothing holds an item of this entity that can write.
    unsafe fn shared<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Shared<'a>>;
}

/// Asks for nothing to write, so a `&World` is enough.
///
/// # Safety
/// `Item` and `Shared` only read.
pub unsafe trait ReadOnlyQueryData: QueryData {
    fn fetch_from(world: &World) -> Self::Fetch<'_>;
}

/// Whether a system of the module that holds a `K` may ask for it.
#[diagnostic::on_unimplemented(
    message = "this system may not ask for `{Self}`",
    note = "engine state is written only by systems of the module that holds its key"
)]
pub trait OpenTo<K> {}

pub struct ReadFetch<'w, T>(Option<(&'w Members, &'w [T], u64)>);
impl<T> Clone for ReadFetch<'_, T> {
    fn clone(&self) -> Self {
        Self(self.0)
    }
}
impl<'w, T: Component> ReadFetch<'w, T> {
    fn new(pool: Option<&'w Pool<T>>) -> Self {
        Self(pool.map(|pool| (pool.members(), pool.values(), pool.revision())))
    }
    fn get(&self, entity: EntityId) -> Option<&'w T> {
        let (members, values, _) = self.0?;
        members.place_of(entity).map(|place| &values[place])
    }
}

pub struct WriteFetch<'w, T> {
    pool: Option<(&'w Members, *mut T, &'w Cell<u64>)>,
    alone: PhantomData<&'w mut [T]>,
}
impl<T> Clone for WriteFetch<'_, T> {
    fn clone(&self) -> Self {
        Self {
            pool: self.pool,
            alone: PhantomData,
        }
    }
}

// SAFETY: it only reads, from a pool that is lent out to read.
unsafe impl<T: Component> QueryData for &T {
    type Fetch<'w> = ReadFetch<'w, T>;
    type Item<'a> = &'a T;
    type Shared<'a> = &'a T;
    fn declare(access: &mut Access) {
        access.read(Accessed::Component(T::NAME));
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        let pool = parts.pools.read(TypeId::of::<T>(), T::NAME);
        ReadFetch::new(pool.and_then(|pool| (pool as &dyn Any).downcast_ref()))
    }
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
        fetch
    }
    fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w> {
        fetch
            .0
            .map_or(Candidates::None, |(members, ..)| Candidates::Of(members))
    }
    fn revision(fetch: &Self::Fetch<'_>) -> u64 {
        fetch.0.map_or(0, |(.., revision)| revision)
    }
    unsafe fn item<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<&'a T> {
        fetch.get(entity)
    }
    unsafe fn shared<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<&'a T> {
        fetch.get(entity)
    }
}
// SAFETY: it only reads.
unsafe impl<T: Component> ReadOnlyQueryData for &T {
    fn fetch_from(world: &World) -> Self::Fetch<'_> {
        ReadFetch::new(world.pool())
    }
}
impl<K, T: GameReadable> OpenTo<K> for &T {}

// SAFETY: the pool is lent out to write, which happens once, and each entity has a value of its own in it.
unsafe impl<T: Component> QueryData for &mut T {
    type Fetch<'w> = WriteFetch<'w, T>;
    type Item<'a> = T::Write<'a>;
    type Shared<'a> = &'a T;
    fn declare(access: &mut Access) {
        access.write(Accessed::Component(T::NAME));
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        let pool = parts.pools.write(TypeId::of::<T>(), T::NAME);
        let pool = pool.and_then(|pool| (pool as &'w mut dyn Any).downcast_mut::<Pool<T>>());
        let pool = pool.map(|pool| {
            let (members, values, changes) = pool.view_mut();
            (members, values.as_mut_ptr(), changes)
        });
        WriteFetch {
            pool,
            alone: PhantomData,
        }
    }
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
        WriteFetch {
            pool: fetch.pool,
            alone: PhantomData,
        }
    }
    fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w> {
        fetch
            .pool
            .map_or(Candidates::None, |(members, ..)| Candidates::Of(members))
    }
    fn revision(_: &Self::Fetch<'_>) -> u64 {
        0
    }
    unsafe fn item<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<T::Write<'a>> {
        let (members, values, changes) = fetch.pool?;
        let place = members.place_of(entity)?;
        // SAFETY: the pool has a value at the place of each member, and the caller holds no other item of the entity.
        Some(T::write(unsafe { &mut *values.add(place) }, changes))
    }
    unsafe fn shared<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<&'a T> {
        let (members, values, _) = fetch.pool?;
        let place = members.place_of(entity)?;
        // SAFETY: the pool has a value at the place of each member, and nothing writes it for as long as `'a`.
        Some(unsafe { &*values.add(place) })
    }
}
impl<K, T: Component<Key: OpenedBy<K>> + GameReadable> OpenTo<K> for &mut T {}

// SAFETY: as the item in it.
unsafe impl<D: QueryData> QueryData for Option<D> {
    type Fetch<'w> = D::Fetch<'w>;
    type Item<'a> = Option<D::Item<'a>>;
    type Shared<'a> = Option<D::Shared<'a>>;
    fn declare(access: &mut Access) {
        D::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        D::take(parts)
    }
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
        D::shorten(fetch)
    }
    fn candidates<'w>(_: &Self::Fetch<'w>) -> Candidates<'w> {
        Candidates::All
    }
    fn revision(fetch: &Self::Fetch<'_>) -> u64 {
        D::revision(fetch)
    }
    unsafe fn item<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Item<'a>> {
        // SAFETY: the caller promises the same.
        Some(unsafe { D::item(fetch, entity) })
    }
    unsafe fn shared<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Shared<'a>> {
        // SAFETY: the caller promises the same.
        Some(unsafe { D::shared(fetch, entity) })
    }
}
// SAFETY: as the item in it.
unsafe impl<D: ReadOnlyQueryData> ReadOnlyQueryData for Option<D> {
    fn fetch_from(world: &World) -> Self::Fetch<'_> {
        D::fetch_from(world)
    }
}
impl<K, D: OpenTo<K>> OpenTo<K> for Option<D> {}

// SAFETY: it lends nothing.
unsafe impl QueryData for EntityId {
    type Fetch<'w> = PhantomData<&'w ()>;
    type Item<'a> = EntityId;
    type Shared<'a> = EntityId;
    fn declare(_: &mut Access) {}
    fn take<'w>(_: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        PhantomData
    }
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
        fetch
    }
    fn candidates<'w>(_: &Self::Fetch<'w>) -> Candidates<'w> {
        Candidates::All
    }
    fn revision(_: &Self::Fetch<'_>) -> u64 {
        0
    }
    unsafe fn item<'a>(_: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Item<'a>> {
        Some(entity)
    }
    unsafe fn shared<'a>(_: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Shared<'a>> {
        Some(entity)
    }
}
// SAFETY: it lends nothing.
unsafe impl ReadOnlyQueryData for EntityId {
    fn fetch_from(_: &World) -> Self::Fetch<'_> {
        PhantomData
    }
}
impl<K> OpenTo<K> for EntityId {}

/// Which entities a query leaves out.
pub trait QueryFilter {
    type Fetch<'w>: Clone;
    fn declare(access: &mut Access);
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w>;
    fn fetch_from(world: &World) -> Self::Fetch<'_>;
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a>;
    fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w>;
    fn matches(fetch: &Self::Fetch<'_>, entity: EntityId) -> bool;
}

pub struct With<T>(PhantomData<T>);
pub struct Without<T>(PhantomData<T>);

macro_rules! filter {
    ($name:ident, |$fetch:ident| $candidates:expr, |$found:ident| $matches:expr) => {
        impl<T: Component> QueryFilter for $name<T> {
            type Fetch<'w> = ReadFetch<'w, T>;
            fn declare(access: &mut Access) {
                <&T>::declare(access);
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
                <&T>::take(parts)
            }
            fn fetch_from(world: &World) -> Self::Fetch<'_> {
                <&T>::fetch_from(world)
            }
            fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
                fetch
            }
            fn candidates<'w>($fetch: &Self::Fetch<'w>) -> Candidates<'w> {
                $candidates
            }
            fn matches(fetch: &Self::Fetch<'_>, entity: EntityId) -> bool {
                let $found = fetch.get(entity).is_some();
                $matches
            }
        }
    };
}
filter!(With, |fetch| <&T>::candidates(fetch), |found| found);
filter!(Without, |_fetch| Candidates::All, |found| !found);

macro_rules! tuples {
    ($($name:ident $place:tt)*) => {
        #[allow(unused_unsafe, unused_variables, clippy::unused_unit)]
        // SAFETY: as the items in it; two that write the same component cannot be taken together.
        unsafe impl<$($name: QueryData),*> QueryData for ($($name,)*) {
            type Fetch<'w> = ($($name::Fetch<'w>,)*);
            type Item<'a> = ($($name::Item<'a>,)*);
            type Shared<'a> = ($($name::Shared<'a>,)*);
            fn declare(access: &mut Access) {
                $($name::declare(access);)*
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
                ($($name::take(parts),)*)
            }
            fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
                ($($name::shorten(fetch.$place),)*)
            }
            fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w> {
                Candidates::All$(.and($name::candidates(&fetch.$place)))*
            }
            fn revision(fetch: &Self::Fetch<'_>) -> u64 {
                0 $(+ $name::revision(&fetch.$place))*
            }
            unsafe fn item<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Item<'a>> {
                // SAFETY: the caller promises the same.
                unsafe { Some(($($name::item(&fetch.$place, entity)?,)*)) }
            }
            unsafe fn shared<'a>(fetch: &Self::Fetch<'a>, entity: EntityId) -> Option<Self::Shared<'a>> {
                // SAFETY: the caller promises the same.
                unsafe { Some(($($name::shared(&fetch.$place, entity)?,)*)) }
            }
        }
        #[allow(unused_variables, clippy::unused_unit)]
        // SAFETY: as the items in it.
        unsafe impl<$($name: ReadOnlyQueryData),*> ReadOnlyQueryData for ($($name,)*) {
            fn fetch_from(world: &World) -> Self::Fetch<'_> {
                ($($name::fetch_from(world),)*)
            }
        }
        impl<K, $($name: OpenTo<K>),*> OpenTo<K> for ($($name,)*) {}
        #[allow(unused_variables, clippy::unused_unit)]
        impl<$($name: QueryFilter),*> QueryFilter for ($($name,)*) {
            type Fetch<'w> = ($($name::Fetch<'w>,)*);
            fn declare(access: &mut Access) {
                $($name::declare(access);)*
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
                ($($name::take(parts),)*)
            }
            fn fetch_from(world: &World) -> Self::Fetch<'_> {
                ($($name::fetch_from(world),)*)
            }
            fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
                ($($name::shorten(fetch.$place),)*)
            }
            fn candidates<'w>(fetch: &Self::Fetch<'w>) -> Candidates<'w> {
                Candidates::All$(.and($name::candidates(&fetch.$place)))*
            }
            fn matches(fetch: &Self::Fetch<'_>, entity: EntityId) -> bool {
                true $(&& $name::matches(&fetch.$place, entity))*
            }
        }
    };
}
tuples!();
tuples!(A 0);
tuples!(A 0 B 1);
tuples!(A 0 B 1 C 2);
tuples!(A 0 B 1 C 2 D 3);
tuples!(A 0 B 1 C 2 D 3 E 4);
tuples!(A 0 B 1 C 2 D 3 E 4 F 5);
tuples!(A 0 B 1 C 2 D 3 E 4 F 5 G 6);
tuples!(A 0 B 1 C 2 D 3 E 4 F 5 G 6 H 7);

pub struct Query<'w, D: QueryData, F: QueryFilter = ()> {
    fetch: D::Fetch<'w>,
    filter: F::Fetch<'w>,
    entities: &'w Entities,
}

impl<'w, D: QueryData, F: QueryFilter> Query<'w, D, F> {
    fn candidates(&self) -> CandidateIter<'w> {
        D::candidates(&self.fetch)
            .and(F::candidates(&self.filter))
            .list(self.entities)
    }
    /// Goes on with every added, removed or (for a component written by value) changed component that is read.
    pub fn revision(&self) -> u64 {
        D::revision(&self.fetch)
    }

    /// Every match, by the entity's index, to read.
    pub fn iter(&self) -> Iter<'_, D, F> {
        Iter {
            candidates: self.candidates(),
            fetch: D::shorten(self.fetch.clone()),
            filter: F::shorten(self.filter.clone()),
            visited: &self.entities.visited,
        }
    }
    /// Every match, by the entity's index, to write.
    pub fn iter_mut(&mut self) -> IterMut<'_, D, F> {
        IterMut {
            candidates: self.candidates(),
            fetch: D::shorten(self.fetch.clone()),
            filter: F::shorten(self.filter.clone()),
            visited: &self.entities.visited,
        }
    }
    pub fn get(&self, entity: EntityId) -> Option<D::Shared<'_>> {
        if !F::matches(&self.filter, entity) {
            return None;
        }
        // SAFETY: this query is borrowed to read, so nothing that it lent out to write is left.
        unsafe { D::shared(&D::shorten(self.fetch.clone()), entity) }
    }
    pub fn get_mut(&mut self, entity: EntityId) -> Option<D::Item<'_>> {
        if !F::matches(&self.filter, entity) {
            return None;
        }
        // SAFETY: this query is borrowed to write, so nothing that it lent out is left.
        unsafe { D::item(&D::shorten(self.fetch.clone()), entity) }
    }
    pub fn contains(&self, entity: EntityId) -> bool {
        self.get(entity).is_some()
    }
    pub fn is_empty(&self) -> bool {
        self.iter().next().is_none()
    }
    /// The match with the lowest index.
    pub fn first(&self) -> Option<D::Shared<'_>> {
        self.iter().next()
    }
    pub fn first_mut(&mut self) -> Option<D::Item<'_>> {
        self.iter_mut().next()
    }
}

impl<'w, D: ReadOnlyQueryData, F: QueryFilter> Query<'w, D, F> {
    pub(crate) fn from_world(world: &'w World) -> Self {
        Self {
            fetch: D::fetch_from(world),
            filter: F::fetch_from(world),
            entities: world.entities(),
        }
    }
    /// As `get`, for as long as the world is lent.
    pub fn find(&self, entity: EntityId) -> Option<D::Item<'w>> {
        if !F::matches(&self.filter, entity) {
            return None;
        }
        // SAFETY: what it gives only reads.
        unsafe { D::item(&self.fetch, entity) }
    }
}

impl<D: ReadOnlyQueryData, F: QueryFilter> Clone for Query<'_, D, F> {
    fn clone(&self) -> Self {
        Self {
            fetch: self.fetch.clone(),
            filter: self.filter.clone(),
            entities: self.entities,
        }
    }
}

fn count_visit(visited: &Cell<u64>) {
    visited.set(visited.get() + 1);
}

pub struct Iter<'a, D: QueryData, F: QueryFilter> {
    candidates: CandidateIter<'a>,
    fetch: D::Fetch<'a>,
    filter: F::Fetch<'a>,
    visited: &'a Cell<u64>,
}

impl<'a, D: QueryData, F: QueryFilter> Iterator for Iter<'a, D, F> {
    type Item = D::Shared<'a>;
    fn next(&mut self) -> Option<Self::Item> {
        self.candidates.find_map(|entity| {
            count_visit(self.visited);
            if !F::matches(&self.filter, entity) {
                return None;
            }
            // SAFETY: the query is borrowed to read for `'a`, so nothing that it lent out to write is left.
            unsafe { D::shared(&self.fetch, entity) }
        })
    }
}

pub struct IterMut<'a, D: QueryData, F: QueryFilter> {
    candidates: CandidateIter<'a>,
    fetch: D::Fetch<'a>,
    filter: F::Fetch<'a>,
    visited: &'a Cell<u64>,
}

impl<'a, D: QueryData, F: QueryFilter> Iterator for IterMut<'a, D, F> {
    type Item = D::Item<'a>;
    fn next(&mut self) -> Option<Self::Item> {
        self.candidates.find_map(|entity| {
            count_visit(self.visited);
            if !F::matches(&self.filter, entity) {
                return None;
            }
            // SAFETY: the query is borrowed to write for `'a`, and each entity comes once.
            unsafe { D::item(&self.fetch, entity) }
        })
    }
}

impl<'a, 'w: 'a, D: QueryData, F: QueryFilter> IntoIterator for &'a Query<'w, D, F> {
    type Item = D::Shared<'a>;
    type IntoIter = Iter<'a, D, F>;
    fn into_iter(self) -> Self::IntoIter {
        self.iter()
    }
}
impl<'a, 'w: 'a, D: QueryData, F: QueryFilter> IntoIterator for &'a mut Query<'w, D, F> {
    type Item = D::Item<'a>;
    type IntoIter = IterMut<'a, D, F>;
    fn into_iter(self) -> Self::IntoIter {
        self.iter_mut()
    }
}
impl<'w, D: QueryData, F: QueryFilter> IntoIterator for Query<'w, D, F> {
    type Item = D::Item<'w>;
    type IntoIter = IterMut<'w, D, F>;
    fn into_iter(self) -> Self::IntoIter {
        IterMut {
            candidates: self.candidates(),
            fetch: self.fetch,
            filter: self.filter,
            visited: &self.entities.visited,
        }
    }
}

impl<K, D: QueryData + OpenTo<K>, F: QueryFilter> SystemParam<K> for Query<'_, D, F> {
    type Item<'w> = Query<'w, D, F>;
    fn declare(access: &mut Access) {
        D::declare(access);
        F::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Query<'w, D, F> {
        Query {
            fetch: D::take(parts),
            filter: F::take(parts),
            entities: parts.entities,
        }
    }
}
