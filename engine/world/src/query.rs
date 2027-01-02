//! `Query<(&Door, &mut Transform)>`: every entity that has all of the components, and what it has.
//!
//! An item is `&T`, `&mut T`, `Option` of either, `EntityId`, or a tuple of items. A second parameter filters:
//! `Query<&Door, With<Locked>>`, `Without<Locked>`, or a tuple of filters.

use std::any::{Any, TypeId};
use std::cell::Cell;
use std::marker::PhantomData;

use crate::changes::{Changing, EntityBlock};
use crate::entity::EntityId;
use crate::pool::{
    BLOCK, Component, GameReadable, Members, OpenedBy, Pool, Walk, WalkMut, WritableInPlace,
};
use crate::system::{Access, Accessed};
use crate::world::params::{SystemParam, WorldParts};
use crate::world::{Entities, World};

/// Goes through the entities 64 at a time, as the pools hold them. Blocks are entered, and the bits of a block asked for,
/// in rising order.
pub trait BlockWalk {
    type Item;
    /// The blocks that can have an item, in a group of 64 blocks, one bit each.
    fn used_blocks(&self, group: usize) -> u64;
    /// The entities of the block that have an item, one bit each.
    fn mask(&self, block: usize) -> u64;
    /// `wanted`: the bits that will be asked for.
    fn enter(&mut self, block: usize, wanted: u64);
    fn at(&mut self, bit: u32) -> Option<Self::Item>;
}

impl<'a, T: Component> BlockWalk for Walk<'a, T> {
    type Item = &'a T;
    #[inline]
    fn used_blocks(&self, group: usize) -> u64 {
        self.used_blocks(group)
    }
    #[inline]
    fn mask(&self, block: usize) -> u64 {
        self.mask(block)
    }
    #[inline]
    fn enter(&mut self, block: usize, wanted: u64) {
        self.enter(block, wanted);
    }
    #[inline]
    fn at(&mut self, bit: u32) -> Option<&'a T> {
        self.at(bit)
    }
}
impl<'a, T: Component> BlockWalk for WalkMut<'a, T> {
    type Item = T::Write<'a>;
    #[inline]
    fn used_blocks(&self, group: usize) -> u64 {
        self.used_blocks(group)
    }
    #[inline]
    fn mask(&self, block: usize) -> u64 {
        self.mask(block)
    }
    #[inline]
    fn enter(&mut self, block: usize, wanted: u64) {
        self.enter(block, wanted);
    }
    #[inline]
    fn at(&mut self, bit: u32) -> Option<T::Write<'a>> {
        self.at(bit)
    }
}

pub struct OptionWalk<W>(W);
impl<W: BlockWalk> BlockWalk for OptionWalk<W> {
    type Item = Option<W::Item>;
    fn used_blocks(&self, _: usize) -> u64 {
        u64::MAX
    }
    fn mask(&self, _: usize) -> u64 {
        u64::MAX
    }
    #[inline]
    fn enter(&mut self, block: usize, wanted: u64) {
        self.0.enter(block, wanted);
    }
    #[inline]
    fn at(&mut self, bit: u32) -> Option<Self::Item> {
        Some(self.0.at(bit))
    }
}

pub struct EntityWalk<'a> {
    entities: &'a Entities,
    first: usize,
}
impl BlockWalk for EntityWalk<'_> {
    type Item = EntityId;
    fn used_blocks(&self, _: usize) -> u64 {
        u64::MAX
    }
    fn mask(&self, _: usize) -> u64 {
        u64::MAX
    }
    #[inline]
    fn enter(&mut self, block: usize, _: u64) {
        self.first = block * BLOCK;
    }
    #[inline]
    fn at(&mut self, bit: u32) -> Option<EntityId> {
        Some(self.entities.at(self.first + bit as usize))
    }
}

/// What a query gives for each entity.
#[diagnostic::on_unimplemented(
    message = "`{Self}` cannot be asked for in a Query",
    note = "ask for `&T`, `&mut T`, `Option<&T>`, `EntityId` or a tuple of them",
    note = "an `EntityRef` is made of an `EntityId` by `make_ref` of the parameter `&Entities`"
)]
pub trait QueryData {
    /// What the world lends to it.
    type Fetch<'w>;
    type Item<'a>;
    /// The same to read only.
    type Shared<'a>;
    type Walk<'a>: BlockWalk<Item = Self::Shared<'a>>;
    type WalkMut<'a>: BlockWalk<Item = Self::Item<'a>>;
    fn declare(access: &mut Access);
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w>;
    /// Lends it on for a shorter time.
    fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a>;
    /// Goes on with every added, removed or changed component that is asked for.
    fn revision(fetch: &Self::Fetch<'_>) -> u64;
    fn revised_blocks(fetch: &Self::Fetch<'_>) -> usize;
    fn block_revision(fetch: &Self::Fetch<'_>, block: usize) -> u64;
    fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> Self::Walk<'a>;
    fn walk_mut(fetch: Self::Fetch<'_>) -> Self::WalkMut<'_>;
    fn shared<'a>(fetch: &'a Self::Fetch<'_>, entity: EntityId) -> Option<Self::Shared<'a>>;
    fn item(fetch: Self::Fetch<'_>, entity: EntityId) -> Option<Self::Item<'_>>;
}

/// Asks for nothing to write, so a `&World` is enough.
pub trait ReadOnlyQueryData: QueryData {
    fn fetch_from(world: &World) -> Self::Fetch<'_>;
    fn copy<'w>(fetch: &Self::Fetch<'w>) -> Self::Fetch<'w>;
}

/// Whether a system of the module that holds a `K` may ask for it.
#[diagnostic::on_unimplemented(
    message = "this system may not ask for `{Self}`",
    note = "engine state is written only by systems of the module that holds its key"
)]
pub trait OpenTo<K> {}

impl<T: Component> QueryData for &T {
    type Fetch<'w> = Option<&'w Pool<T>>;
    type Item<'a> = &'a T;
    type Shared<'a> = &'a T;
    type Walk<'a> = Walk<'a, T>;
    type WalkMut<'a> = Walk<'a, T>;
    fn declare(access: &mut Access) {
        access.read(Accessed::Component(T::NAME));
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        let pool = parts.pools.read(TypeId::of::<T>(), T::NAME);
        pool.and_then(|pool| (pool as &dyn Any).downcast_ref())
    }
    fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a> {
        *fetch
    }
    fn revision(fetch: &Self::Fetch<'_>) -> u64 {
        fetch.map_or(0, Pool::revision)
    }
    fn revised_blocks(fetch: &Self::Fetch<'_>) -> usize {
        fetch.map_or(0, Changing::revised_blocks)
    }
    fn block_revision(fetch: &Self::Fetch<'_>, block: usize) -> u64 {
        fetch.map_or(0, |pool| pool.block_revision(block))
    }
    fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> Walk<'a, T> {
        fetch.map(Pool::walk).unwrap_or_default()
    }
    fn walk_mut(fetch: Self::Fetch<'_>) -> Walk<'_, T> {
        fetch.map(Pool::walk).unwrap_or_default()
    }
    fn shared<'a>(fetch: &'a Self::Fetch<'_>, entity: EntityId) -> Option<&'a T> {
        (*fetch)?.get(entity)
    }
    fn item(fetch: Self::Fetch<'_>, entity: EntityId) -> Option<&T> {
        fetch?.get(entity)
    }
}
impl<T: Component> ReadOnlyQueryData for &T {
    fn fetch_from(world: &World) -> Self::Fetch<'_> {
        world.pool()
    }
    fn copy<'w>(fetch: &Self::Fetch<'w>) -> Self::Fetch<'w> {
        *fetch
    }
}
impl<K, T: GameReadable> OpenTo<K> for &T {}

impl<T: Component> QueryData for &mut T {
    type Fetch<'w> = Option<&'w mut Pool<T>>;
    type Item<'a> = T::Write<'a>;
    type Shared<'a> = &'a T;
    type Walk<'a> = Walk<'a, T>;
    type WalkMut<'a> = WalkMut<'a, T>;
    fn declare(access: &mut Access) {
        access.write(Accessed::Component(T::NAME));
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        let pool = parts.pools.write(TypeId::of::<T>(), T::NAME);
        pool.and_then(|pool| (pool as &mut dyn Any).downcast_mut())
    }
    fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a> {
        fetch.as_deref_mut()
    }
    fn revision(fetch: &Self::Fetch<'_>) -> u64 {
        fetch.as_deref().map_or(0, Pool::revision)
    }
    fn revised_blocks(fetch: &Self::Fetch<'_>) -> usize {
        fetch.as_deref().map_or(0, Changing::revised_blocks)
    }
    fn block_revision(fetch: &Self::Fetch<'_>, block: usize) -> u64 {
        fetch
            .as_deref()
            .map_or(0, |pool| pool.block_revision(block))
    }
    fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> Walk<'a, T> {
        fetch.as_deref().map(Pool::walk).unwrap_or_default()
    }
    fn walk_mut(fetch: Self::Fetch<'_>) -> WalkMut<'_, T> {
        fetch.map(Pool::walk_mut).unwrap_or_default()
    }
    fn shared<'a>(fetch: &'a Self::Fetch<'_>, entity: EntityId) -> Option<&'a T> {
        fetch.as_deref()?.get(entity)
    }
    fn item(fetch: Self::Fetch<'_>, entity: EntityId) -> Option<T::Write<'_>> {
        fetch?.get_mut(entity)
    }
}
impl<K, T: Component<Key: OpenedBy<K>> + GameReadable + WritableInPlace> OpenTo<K> for &mut T {}

impl<D: QueryData> QueryData for Option<D> {
    type Fetch<'w> = D::Fetch<'w>;
    type Item<'a> = Option<D::Item<'a>>;
    type Shared<'a> = Option<D::Shared<'a>>;
    type Walk<'a> = OptionWalk<D::Walk<'a>>;
    type WalkMut<'a> = OptionWalk<D::WalkMut<'a>>;
    fn declare(access: &mut Access) {
        D::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        D::take(parts)
    }
    fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a> {
        D::lend(fetch)
    }
    fn revision(fetch: &Self::Fetch<'_>) -> u64 {
        D::revision(fetch)
    }
    fn revised_blocks(fetch: &Self::Fetch<'_>) -> usize {
        D::revised_blocks(fetch)
    }
    fn block_revision(fetch: &Self::Fetch<'_>, block: usize) -> u64 {
        D::block_revision(fetch, block)
    }
    fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> Self::Walk<'a> {
        OptionWalk(D::walk(fetch))
    }
    fn walk_mut(fetch: Self::Fetch<'_>) -> Self::WalkMut<'_> {
        OptionWalk(D::walk_mut(fetch))
    }
    fn shared<'a>(fetch: &'a Self::Fetch<'_>, entity: EntityId) -> Option<Self::Shared<'a>> {
        Some(D::shared(fetch, entity))
    }
    fn item(fetch: Self::Fetch<'_>, entity: EntityId) -> Option<Self::Item<'_>> {
        Some(D::item(fetch, entity))
    }
}
impl<D: ReadOnlyQueryData> ReadOnlyQueryData for Option<D> {
    fn fetch_from(world: &World) -> Self::Fetch<'_> {
        D::fetch_from(world)
    }
    fn copy<'w>(fetch: &Self::Fetch<'w>) -> Self::Fetch<'w> {
        D::copy(fetch)
    }
}
impl<K, D: OpenTo<K>> OpenTo<K> for Option<D> {}

impl QueryData for EntityId {
    type Fetch<'w> = &'w Entities;
    type Item<'a> = EntityId;
    type Shared<'a> = EntityId;
    type Walk<'a> = EntityWalk<'a>;
    type WalkMut<'a> = EntityWalk<'a>;
    fn declare(_: &mut Access) {}
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
        parts.entities
    }
    fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a> {
        fetch
    }
    fn revision(_: &Self::Fetch<'_>) -> u64 {
        0
    }
    fn revised_blocks(_: &Self::Fetch<'_>) -> usize {
        0
    }
    fn block_revision(_: &Self::Fetch<'_>, _: usize) -> u64 {
        0
    }
    fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> EntityWalk<'a> {
        Self::walk_mut(fetch)
    }
    fn walk_mut(entities: Self::Fetch<'_>) -> EntityWalk<'_> {
        EntityWalk { entities, first: 0 }
    }
    fn shared(_: &Self::Fetch<'_>, entity: EntityId) -> Option<EntityId> {
        Some(entity)
    }
    fn item(_: Self::Fetch<'_>, entity: EntityId) -> Option<Self::Item<'_>> {
        Some(entity)
    }
}
impl ReadOnlyQueryData for EntityId {
    fn fetch_from(world: &World) -> Self::Fetch<'_> {
        world.entities()
    }
    fn copy<'w>(fetch: &Self::Fetch<'w>) -> Self::Fetch<'w> {
        fetch
    }
}
impl<K> OpenTo<K> for EntityId {}

/// Which entities a query leaves out.
pub trait QueryFilter {
    type Fetch<'w>: Copy;
    fn declare(access: &mut Access);
    fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w>;
    fn fetch_from(world: &World) -> Self::Fetch<'_>;
    fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a>;
    /// The blocks that it can let entities through of, in a group of 64 blocks, one bit each.
    fn used_blocks(fetch: Self::Fetch<'_>, group: usize) -> u64;
    /// The entities of the block that it lets through, one bit each.
    fn mask(fetch: Self::Fetch<'_>, block: usize) -> u64;
    fn matches(fetch: Self::Fetch<'_>, entity: EntityId) -> bool;
}

pub struct With<T>(PhantomData<T>);
pub struct Without<T>(PhantomData<T>);

macro_rules! filter {
    ($name:ident, |$used:ident| $blocks:expr, |$has:ident| $mask:expr, |$found:ident| $matches:expr) => {
        impl<T: Component> QueryFilter for $name<T> {
            type Fetch<'w> = Option<&'w Members>;
            fn declare(access: &mut Access) {
                <&T>::declare(access);
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
                <&T>::take(parts).map(Pool::members)
            }
            fn fetch_from(world: &World) -> Self::Fetch<'_> {
                world.pool::<T>().map(Pool::members)
            }
            fn shorten<'a, 'w: 'a>(fetch: Self::Fetch<'w>) -> Self::Fetch<'a> {
                fetch
            }
            fn used_blocks(fetch: Self::Fetch<'_>, group: usize) -> u64 {
                let $used = fetch.map_or(0, |members| members.used_blocks(group));
                $blocks
            }
            fn mask(fetch: Self::Fetch<'_>, block: usize) -> u64 {
                let $has = fetch.map_or(0, |members| members.mask(block));
                $mask
            }
            fn matches(fetch: Self::Fetch<'_>, entity: EntityId) -> bool {
                let $found = fetch.is_some_and(|members| members.contains(entity));
                $matches
            }
        }
    };
}
filter!(With, |used| used, |has| has, |found| found);
filter!(Without, |_used| u64::MAX, |has| !has, |found| !found);

macro_rules! tuples {
    ($($name:ident $place:tt)*) => {
        #[allow(unused_variables, clippy::unused_unit)]
        impl<$($name: BlockWalk),*> BlockWalk for ($($name,)*) {
            type Item = ($($name::Item,)*);
            #[inline]
            fn used_blocks(&self, group: usize) -> u64 {
                u64::MAX $(& self.$place.used_blocks(group))*
            }
            #[inline]
            fn mask(&self, block: usize) -> u64 {
                u64::MAX $(& self.$place.mask(block))*
            }
            #[inline]
            fn enter(&mut self, block: usize, wanted: u64) {
                $(self.$place.enter(block, wanted);)*
            }
            #[inline]
            fn at(&mut self, bit: u32) -> Option<Self::Item> {
                // Each walk must hear of every bit, also when one before it has nothing there.
                let found = ($(self.$place.at(bit),)*);
                Some(($(found.$place?,)*))
            }
        }
        #[allow(unused_variables, clippy::unused_unit)]
        impl<$($name: QueryData),*> QueryData for ($($name,)*) {
            type Fetch<'w> = ($($name::Fetch<'w>,)*);
            type Item<'a> = ($($name::Item<'a>,)*);
            type Shared<'a> = ($($name::Shared<'a>,)*);
            type Walk<'a> = ($($name::Walk<'a>,)*);
            type WalkMut<'a> = ($($name::WalkMut<'a>,)*);
            fn declare(access: &mut Access) {
                $($name::declare(access);)*
            }
            fn take<'w>(parts: &mut WorldParts<'w>) -> Self::Fetch<'w> {
                ($($name::take(parts),)*)
            }
            fn lend<'a>(fetch: &'a mut Self::Fetch<'_>) -> Self::Fetch<'a> {
                ($($name::lend(&mut fetch.$place),)*)
            }
            fn revision(fetch: &Self::Fetch<'_>) -> u64 {
                0 $(+ $name::revision(&fetch.$place))*
            }
            fn revised_blocks(fetch: &Self::Fetch<'_>) -> usize {
                0 $(.max($name::revised_blocks(&fetch.$place)))*
            }
            fn block_revision(fetch: &Self::Fetch<'_>, block: usize) -> u64 {
                0 $(+ $name::block_revision(&fetch.$place, block))*
            }
            fn walk<'a>(fetch: &'a Self::Fetch<'_>) -> Self::Walk<'a> {
                ($($name::walk(&fetch.$place),)*)
            }
            fn walk_mut(fetch: Self::Fetch<'_>) -> Self::WalkMut<'_> {
                ($($name::walk_mut(fetch.$place),)*)
            }
            fn shared<'a>(fetch: &'a Self::Fetch<'_>, entity: EntityId) -> Option<Self::Shared<'a>> {
                Some(($($name::shared(&fetch.$place, entity)?,)*))
            }
            fn item(fetch: Self::Fetch<'_>, entity: EntityId) -> Option<Self::Item<'_>> {
                Some(($($name::item(fetch.$place, entity)?,)*))
            }
        }
        #[allow(unused_variables, clippy::unused_unit)]
        impl<$($name: ReadOnlyQueryData),*> ReadOnlyQueryData for ($($name,)*) {
            fn fetch_from(world: &World) -> Self::Fetch<'_> {
                ($($name::fetch_from(world),)*)
            }
            fn copy<'w>(fetch: &Self::Fetch<'w>) -> Self::Fetch<'w> {
                ($($name::copy(&fetch.$place),)*)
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
            #[inline]
            fn used_blocks(fetch: Self::Fetch<'_>, group: usize) -> u64 {
                u64::MAX $(& $name::used_blocks(fetch.$place, group))*
            }
            #[inline]
            fn mask(fetch: Self::Fetch<'_>, block: usize) -> u64 {
                u64::MAX $(& $name::mask(fetch.$place, block))*
            }
            fn matches(fetch: Self::Fetch<'_>, entity: EntityId) -> bool {
                true $(&& $name::matches(fetch.$place, entity))*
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

impl<D: QueryData, F: QueryFilter> Query<'_, D, F> {
    /// Goes on with every added, removed or changed component that is asked for. One that is not written by value counts as
    /// changed when it is lent to write.
    pub fn revision(&self) -> u64 {
        D::revision(&self.fetch)
    }

    /// Every match, by the entity's index, to read.
    pub fn iter(&self) -> Iter<'_, D::Walk<'_>, F> {
        Iter::new(D::walk(&self.fetch), F::shorten(self.filter), self.entities)
    }
    /// Every match, by the entity's index, to write.
    pub fn iter_mut(&mut self) -> Iter<'_, D::WalkMut<'_>, F> {
        Iter::new(
            D::walk_mut(D::lend(&mut self.fetch)),
            F::shorten(self.filter),
            self.entities,
        )
    }
    /// The matches among the entities of the block, to read.
    pub fn iter_in(&self, block: EntityBlock) -> Iter<'_, D::Walk<'_>, F> {
        self.iter().only_in(block)
    }
    pub fn iter_mut_in(&mut self, block: EntityBlock) -> Iter<'_, D::WalkMut<'_>, F> {
        self.iter_mut().only_in(block)
    }
    fn matches(&self, entity: EntityId) -> bool {
        self.entities.is_alive(entity) && F::matches(self.filter, entity)
    }
    pub fn get(&self, entity: EntityId) -> Option<D::Shared<'_>> {
        self.matches(entity)
            .then(|| D::shared(&self.fetch, entity))?
    }
    pub fn get_mut(&mut self, entity: EntityId) -> Option<D::Item<'_>> {
        self.matches(entity)
            .then(|| D::item(D::lend(&mut self.fetch), entity))?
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

/// A filter would let entities come and go unnoticed.
impl<D: QueryData> Changing for Query<'_, D> {
    fn revised_blocks(&self) -> usize {
        D::revised_blocks(&self.fetch)
    }
    fn block_revision(&self, block: usize) -> u64 {
        D::block_revision(&self.fetch, block)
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
        self.matches(entity)
            .then(|| D::item(D::copy(&self.fetch), entity))?
    }
}

impl<D: ReadOnlyQueryData, F: QueryFilter> Clone for Query<'_, D, F> {
    fn clone(&self) -> Self {
        Self {
            fetch: D::copy(&self.fetch),
            filter: self.filter,
            entities: self.entities,
        }
    }
}

pub struct Iter<'a, W, F: QueryFilter> {
    walk: W,
    filter: F::Fetch<'a>,
    entities: &'a Entities,
    visited: &'a Cell<u64>,
    next_group: usize,
    end_group: usize,
    /// The blocks of the group that are still to come.
    blocks: u64,
    /// The matches of the block that are still to come.
    left: u64,
}

impl<'a, W: BlockWalk, F: QueryFilter> Iter<'a, W, F> {
    fn new(walk: W, filter: F::Fetch<'a>, entities: &'a Entities) -> Self {
        Self {
            walk,
            filter,
            entities,
            visited: &entities.visited,
            next_group: 0,
            end_group: entities.blocks().div_ceil(BLOCK),
            blocks: 0,
            left: 0,
        }
    }

    /// For one that has not begun.
    fn only_in(mut self, EntityBlock(block): EntityBlock) -> Self {
        let group = block / BLOCK;
        let used = self.walk.used_blocks(group) & F::used_blocks(self.filter, group);
        self.blocks = used & 1 << (block % BLOCK);
        (self.next_group, self.end_group) = (group + 1, group + 1);
        self
    }

    /// Whether there is another block with matches.
    fn enter_next_block(&mut self) -> bool {
        loop {
            while self.blocks == 0 {
                if self.next_group >= self.end_group {
                    return false;
                }
                self.blocks = self.walk.used_blocks(self.next_group)
                    & F::used_blocks(self.filter, self.next_group);
                self.next_group += 1;
            }
            let block = (self.next_group - 1) * BLOCK + self.blocks.trailing_zeros() as usize;
            self.blocks &= self.blocks - 1;
            self.left =
                self.entities.living(block) & self.walk.mask(block) & F::mask(self.filter, block);
            if self.left != 0 {
                self.visited
                    .set(self.visited.get() + u64::from(self.left.count_ones()));
                self.walk.enter(block, self.left);
                return true;
            }
        }
    }
}

impl<W: BlockWalk, F: QueryFilter> Iterator for Iter<'_, W, F> {
    type Item = W::Item;
    #[inline]
    fn next(&mut self) -> Option<W::Item> {
        if self.left == 0 && !self.enter_next_block() {
            return None;
        }
        let bit = self.left.trailing_zeros();
        self.left &= self.left - 1;
        self.walk.at(bit)
    }
}

impl<'a, 'w: 'a, D: QueryData, F: QueryFilter> IntoIterator for &'a Query<'w, D, F> {
    type Item = D::Shared<'a>;
    type IntoIter = Iter<'a, D::Walk<'a>, F>;
    fn into_iter(self) -> Self::IntoIter {
        self.iter()
    }
}
impl<'a, 'w: 'a, D: QueryData, F: QueryFilter> IntoIterator for &'a mut Query<'w, D, F> {
    type Item = D::Item<'a>;
    type IntoIter = Iter<'a, D::WalkMut<'a>, F>;
    fn into_iter(self) -> Self::IntoIter {
        self.iter_mut()
    }
}
impl<'w, D: QueryData, F: QueryFilter> IntoIterator for Query<'w, D, F> {
    type Item = D::Item<'w>;
    type IntoIter = Iter<'w, D::WalkMut<'w>, F>;
    fn into_iter(self) -> Self::IntoIter {
        Iter::new(D::walk_mut(self.fetch), self.filter, self.entities)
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
