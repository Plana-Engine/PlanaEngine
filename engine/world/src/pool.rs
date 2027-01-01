//! Where the components of one type live: values side by side, found by entity through a sparse index.

use std::any::Any;
use std::cell::{Cell, RefCell};
use std::num::NonZeroU32;
use std::ops::Deref;
use std::rc::Rc;

use crate::changes::Changing;
use crate::entity::EntityId;
use crate::saved_blocks::{SavedBlocks, SavedCopy};
use crate::world::World;
use crate::world::sharing::{PeerValue, unpack_checked};
use plana_core::bits::BitWriter;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect, TypeInfo};
pub use plana_derive::Component;

/// Data on an entity. `#[derive(Component)]` writes it, from `#[component(...)]`:
/// `key = K`: only the module that holds a `K` writes it. `runtime_of = C`: engine state that comes and goes with `C`.
/// `moves_entity`, or `moves_entity = Self::is_moving`: the engine moves an entity that has it, or whose value says so.
/// `by_value`: written through `Tracked::set`, so that readers notice real changes. `authoring_only`: systems cannot
/// read it. `only_by_commands`: `Commands` insert it, which check it; a query does not write it.
pub trait Component: Reflect + Send + Sync {
    type Key: 'static;
    const OWNED: bool;
    /// Registers the component this one is the runtime state of.
    const RUNTIME_OF: Option<fn(&mut World) -> usize>;
    /// Whether the engine moves the entity because of it, so that all machines of a multiplayer game share the entity.
    const MOVES_ENTITY: Option<fn(&Self) -> bool>;
    type Write<'a>;
    fn write<'a>(stored: &'a mut Self, change: Change<'a>) -> Self::Write<'a>;
    fn replace(stored: &mut Self, value: Self, change: Change);
}

pub trait ByValue: Component + PartialEq {}
pub trait GameReadable: Component {}
#[diagnostic::on_unimplemented(
    message = "a query cannot write `{Self}`",
    note = "insert it with `Commands`, which check it"
)]
pub trait WritableInPlace: Component {}

/// The key of a component that anyone may write.
pub enum Open {}
/// Whether a system that holds a `K` may write a component with this key.
#[diagnostic::on_unimplemented(
    message = "this component is written only by the module that holds `{Self}`"
)]
pub trait OpenedBy<K> {}
impl<K> OpenedBy<K> for Open {}

/// Makes a key type that only the module that names it here can create.
#[macro_export]
macro_rules! write_key {
    ($($(#[$doc:meta])* $visible:vis $name:ident;)*) => { $(
        $(#[$doc])*
        $visible struct $name(());
        impl $crate::pool::OpenedBy<$name> for $name {}
    )* };
}

/// How often something changed, in all and in each block of 64 entities.
#[derive(Clone, Default)]
pub(crate) struct Revisions {
    total: Cell<u64>,
    blocks: Vec<Cell<u64>>,
}

impl Revisions {
    pub fn of(&self, block: usize) -> u64 {
        self.blocks.get(block).map_or(0, Cell::get)
    }
    pub fn note(&self, block: usize) {
        self.total.set(self.total.get() + 1);
        self.blocks[block].set(self.blocks[block].get() + 1);
    }
    pub fn grow(&mut self, blocks: usize) {
        if blocks > self.blocks.len() {
            self.blocks.resize_with(blocks, Cell::default);
        }
    }
    /// Goes past what `other` had reached too, so that nobody who followed either one takes this for what they know.
    fn go_past(&mut self, other: &Self) {
        self.grow(other.blocks.len());
        let past = |own: &Cell<u64>, other: u64| own.set(own.get().max(other) + 1);
        past(&self.total, other.total.get());
        for (block, own) in self.blocks.iter().enumerate() {
            past(own, other.of(block));
        }
    }
    pub(crate) fn note_everywhere(&mut self) {
        self.go_past(&Self::default());
    }
}

/// Where a value that is lent to write notes that it changed.
#[derive(Clone, Copy)]
pub struct Change<'a> {
    revisions: &'a Revisions,
    block: usize,
}

impl Change<'_> {
    pub fn note(self) {
        self.revisions.note(self.block);
    }
}

/// A component written by value: a value equal to the stored one is no change.
pub struct Tracked<'a, T> {
    stored: &'a mut T,
    change: Change<'a>,
}

impl<'a, T: PartialEq> Tracked<'a, T> {
    pub fn new(stored: &'a mut T, change: Change<'a>) -> Self {
        Self { stored, change }
    }
    pub fn set(&mut self, value: T) {
        if *self.stored != value {
            *self.stored = value;
            self.change.note();
        }
    }
}
impl<T: PartialEq + Clone> Tracked<'_, T> {
    pub fn edit(&mut self, change: impl FnOnce(&mut T)) {
        let mut edited = self.stored.clone();
        change(&mut edited);
        self.set(edited);
    }
}
impl<T> Deref for Tracked<'_, T> {
    type Target = T;
    fn deref(&self) -> &T {
        self.stored
    }
}

/// Entity indices in a block: one for each bit of its mask.
pub(crate) const BLOCK: usize = u64::BITS as usize;

/// The bits below this one.
fn below(bit: u32) -> u64 {
    (1 << bit) - 1
}
fn block_and_bit(entity: EntityId) -> (usize, u32) {
    (entity.index as usize / BLOCK, entity.index % u64::BITS)
}

/// Which entities have the component. Entities are kept in blocks of 64 indices, so that a value's place in its block is
/// the number of members before it: there is no order to keep and nothing to look up.
#[derive(Default)]
pub struct Members {
    masks: Vec<u64>,
    /// One bit for each block that has members, so that a search for a rare component skips 4,096 entities at a time.
    used_blocks: Vec<u64>,
    /// The generation of each member of a block.
    generations: Vec<Vec<NonZeroU32>>,
    count: usize,
    revisions: Revisions,
}

impl Members {
    pub fn len(&self) -> usize {
        self.count
    }
    pub fn is_empty(&self) -> bool {
        self.count == 0
    }
    /// By index.
    pub fn iter(&self) -> impl Iterator<Item = EntityId> {
        (0_u32..)
            .step_by(BLOCK)
            .zip(&self.masks)
            .zip(&self.generations)
            .flat_map(|((first, &mask), generations)| {
                let indices = (0..u64::BITS)
                    .filter(move |bit| mask >> bit & 1 == 1)
                    .map(move |bit| first + bit);
                indices
                    .zip(generations)
                    .map(|(index, &generation)| EntityId { index, generation })
            })
    }

    /// Goes on with every added and removed one.
    pub fn revision(&self) -> u64 {
        self.revisions.total.get()
    }

    /// The members among the 64 entities of a block, one bit each.
    pub(crate) fn mask(&self, block: usize) -> u64 {
        self.masks.get(block).copied().unwrap_or(0)
    }

    /// The blocks with members in a group of 64 blocks, one bit each.
    pub(crate) fn used_blocks(&self, group: usize) -> u64 {
        self.used_blocks.get(group).copied().unwrap_or(0)
    }
    pub fn contains(&self, entity: EntityId) -> bool {
        self.find(entity).is_some()
    }

    /// The block, and the place in it.
    fn find(&self, entity: EntityId) -> Option<(usize, usize)> {
        let (block, bit) = block_and_bit(entity);
        let mask = self.mask(block);
        let place = (mask & below(bit)).count_ones() as usize;
        (mask >> bit & 1 == 1 && self.generations[block][place] == entity.generation)
            .then_some((block, place))
    }

    /// Where the value of a new member goes.
    fn add(&mut self, entity: EntityId) -> (usize, usize) {
        let (block, bit) = block_and_bit(entity);
        if block >= self.masks.len() {
            self.masks.resize(block + 1, 0);
            self.generations.resize_with(block + 1, Vec::new);
            self.revisions.grow(block + 1);
            self.used_blocks.resize(block / BLOCK + 1, 0);
        }
        let place = (self.masks[block] & below(bit)).count_ones() as usize;
        assert!(
            self.masks[block] >> bit & 1 == 0,
            "the entity that lived here before still has its component"
        );
        self.masks[block] |= 1 << bit;
        self.used_blocks[block / BLOCK] |= 1 << (block % BLOCK);
        self.generations[block].insert(place, entity.generation);
        self.count += 1;
        self.revisions.note(block);
        (block, place)
    }

    fn remove(&mut self, entity: EntityId) -> Option<(usize, usize)> {
        let (block, place) = self.find(entity)?;
        self.masks[block] &= !(1 << block_and_bit(entity).1);
        if self.masks[block] == 0 {
            self.used_blocks[block / BLOCK] &= !(1 << (block % BLOCK));
        }
        self.generations[block].remove(place);
        self.count -= 1;
        self.revisions.note(block);
        Some((block, place))
    }

    fn clear(&mut self) {
        let mut revisions = std::mem::take(&mut self.revisions);
        revisions.note_everywhere();
        *self = Self {
            revisions,
            ..Self::default()
        };
    }
}

impl Changing for Members {
    fn revised_blocks(&self) -> usize {
        self.revisions.blocks.len()
    }
    fn block_revision(&self, block: usize) -> u64 {
        self.revisions.of(block)
    }
}

#[derive(Default)]
pub struct Pool<T> {
    members: Members,
    /// Of each block, by entity.
    values: Vec<Vec<T>>,
    changes: Revisions,
    saved_blocks: SavedBlocks<SavedBlock<T>>,
    saved: RefCell<SavedCopy<SavedPool<T>>>,
}

struct SavedBlock<T> {
    mask: u64,
    generations: Vec<NonZeroU32>,
    values: Vec<T>,
}

/// What a pool held.
struct SavedPool<T> {
    blocks: Vec<Option<Rc<SavedBlock<T>>>>,
    member_revisions: Revisions,
    changes: Revisions,
}

impl<T: Component> Pool<T> {
    pub fn members(&self) -> &Members {
        &self.members
    }
    /// Goes on with every added, removed or changed one. A component that is not written by value counts as changed when
    /// it is lent to write.
    pub fn revision(&self) -> u64 {
        self.members.revisions.total.get() + self.changes.total.get()
    }
    pub fn get(&self, entity: EntityId) -> Option<&T> {
        let (block, place) = self.members.find(entity)?;
        Some(&self.values[block][place])
    }
    pub fn get_mut(&mut self, entity: EntityId) -> Option<T::Write<'_>> {
        let (block, place) = self.members.find(entity)?;
        let change = Change {
            revisions: &self.changes,
            block,
        };
        Some(T::write(&mut self.values[block][place], change))
    }
    pub fn insert(&mut self, entity: EntityId, value: T) {
        if let Some((block, place)) = self.members.find(entity) {
            let change = Change {
                revisions: &self.changes,
                block,
            };
            T::replace(&mut self.values[block][place], value, change);
        } else {
            let (block, place) = self.members.add(entity);
            if block >= self.values.len() {
                self.values.resize_with(block + 1, Vec::new);
                self.changes.grow(block + 1);
            }
            self.values[block].insert(place, value);
        }
    }

    pub(crate) fn walk(&self) -> Walk<'_, T> {
        Walk {
            members: Some(&self.members),
            blocks: self.values.iter(),
            next_block: 0,
            values: [].iter(),
            left: 0,
            all_wanted: false,
        }
    }
    pub(crate) fn walk_mut(&mut self) -> WalkMut<'_, T> {
        WalkMut {
            members: Some(&self.members),
            blocks: self.values.iter_mut(),
            next_block: 0,
            values: [].iter_mut(),
            left: 0,
            all_wanted: false,
            changes: Some(&self.changes),
        }
    }
}

impl<T> Changing for Pool<T> {
    fn revised_blocks(&self) -> usize {
        self.members.revised_blocks()
    }
    fn block_revision(&self, block: usize) -> u64 {
        self.members.block_revision(block) + self.changes.of(block)
    }
}

macro_rules! walk {
    ($name:ident, $values:ident, $iterate:ident, $empty:expr, |$walk:ident, $value:ident| $item:expr, $item_type:ty, $($field:ident: $type:ty = $none:expr)?) => {
        /// Goes through a pool block by block, and in a block from entity to entity.
        pub struct $name<'a, T> {
            members: Option<&'a Members>,
            blocks: std::slice::$values<'a, Vec<T>>,
            next_block: usize,
            values: std::slice::$values<'a, T>,
            /// The members that `values` still holds.
            left: u64,
            /// Every member of the block is asked for, so the next value is the right one.
            all_wanted: bool,
            $($field: $type,)?
        }
        impl<T> Default for $name<'_, T> {
            fn default() -> Self {
                Self { members: None, blocks: $empty, next_block: 0, values: $empty, left: 0, all_wanted: false, $($field: $none,)? }
            }
        }
        impl<'a, T: Component> $name<'a, T> {
            #[inline]
            pub(crate) fn used_blocks(&self, group: usize) -> u64 {
                self.members.map_or(0, |members| members.used_blocks(group))
            }
            #[inline]
            pub fn mask(&self, block: usize) -> u64 {
                self.members.map_or(0, |members| members.mask(block))
            }
            /// Blocks are entered in rising order.
            #[inline]
            pub fn enter(&mut self, block: usize, wanted: u64) {
                self.left = self.mask(block);
                self.all_wanted = self.left == wanted;
                if self.left != 0 && let Some(values) = self.blocks.nth(block - self.next_block) {
                    self.next_block = block + 1;
                    self.values = values.$iterate();
                }
            }
            /// Bits are asked for in rising order.
            #[inline]
            pub fn at(&mut self, bit: u32) -> Option<$item_type> {
                let $value = if self.all_wanted {
                    self.values.next()
                } else if self.left >> bit & 1 == 0 {
                    None
                } else {
                    let skipped = self.left & below(bit);
                    self.left &= !(below(bit) | 1 << bit);
                    self.values.nth(skipped.count_ones() as usize)
                }?;
                let $walk = self;
                Some($item)
            }
        }
    };
}
walk!(Walk, Iter, iter, [].iter(), |_walk, value| value, &'a T,);
walk!(WalkMut, IterMut, iter_mut, [].iter_mut(), |walk, value| T::write(value, Change { revisions: walk.changes?, block: walk.next_block - 1 }), T::Write<'a>, changes: Option<&'a Revisions> = None);

/// A pool of a component type that is known only while the program runs.
pub trait AnyPool: Any {
    fn info(&self) -> &'static TypeInfo;
    /// Engine state that only its module writes.
    fn is_owned(&self) -> bool;
    fn members(&self) -> &Members;
    fn add_default_if_missing(&mut self, entity: EntityId);
    fn read_json(&self, entity: EntityId, filter: FieldFilter) -> Option<Json>;
    fn default_json(&self) -> Json;
    /// The entity's value, or the default one, with the patch applied; `store` takes it.
    fn patched(
        &self,
        entity: Option<EntityId>,
        patch: &Json,
        filter: FieldFilter,
    ) -> Result<Box<dyn Any>>;
    fn store(&mut self, entity: EntityId, value: Box<dyn Any>);
    fn clone_empty(&self) -> Box<dyn AnyPool>;
    /// A copy of all members and values, for `restore`. The same one as before while nothing changed.
    fn save(&self) -> Rc<dyn Any>;
    /// Takes the members and values of a saved copy; the revisions still go on, so that caches notice.
    fn restore(&mut self, saved: &dyn Any);
    fn remove(&mut self, entity: EntityId);
    fn clear(&mut self);
    /// Whether some values make the engine move their entity.
    fn can_move(&self) -> bool;
    /// Whether the engine moves the entity because of its value.
    fn moves(&self, entity: EntityId) -> bool;
    /// Removes the values of these entities and returns them with who has each; `None` when they have none.
    fn take_out(&mut self, entities: &[EntityId]) -> Option<TakenValues>;
    /// Inserts copies of what `take_out` returned.
    fn put_back(&mut self, taken: &dyn Any);
    fn file_form(&self) -> FileForm;

    /// Whether some values of the component make their entity one that all machines of a multiplayer game share.
    fn can_share(&self) -> bool;
    fn shares(&self, entity: EntityId) -> bool;
    /// Writes a field that has a `FieldInfo::replication`.
    fn pack_field(&self, entity: EntityId, index: usize, writer: &mut BitWriter);
    /// The entity's value, or the default one, with what another machine sent; `store` takes it.
    fn with_peer_values(&self, entity: EntityId, sent: &[PeerValue]) -> Option<Box<dyn Any>>;

    fn len(&self) -> usize {
        self.members().len()
    }
    fn is_empty(&self) -> bool {
        self.len() == 0
    }
    fn contains(&self, entity: EntityId) -> bool {
        self.members().contains(entity)
    }
    /// Whether a person or an agent may add, change and remove it on an entity.
    fn is_editable(&self) -> bool {
        !self.is_owned() && !self.info().fixed_at_spawn
    }
}

/// What `AnyPool::take_out` gave: the values with who has each.
pub type TakenValues = Box<dyn Any + Send + Sync>;

/// How the values of a component are written and read, on any thread.
#[derive(Clone, Copy)]
pub struct FileForm {
    pub component: &'static str,
    pub to_json: fn(&dyn Any) -> Vec<(EntityId, Json)>,
    pub from_json: fn(Vec<(EntityId, &Json)>) -> Result<TakenValues>,
    /// Copies of the values of whom each closure picks.
    pub pick: fn(&[PickedValues]) -> TakenValues,
    pub default_json: fn() -> Json,
}

pub type PickedValues<'a> = (&'a dyn Any, &'a dyn Fn(EntityId) -> bool);

pub(crate) fn taken_values<T: Component>(taken: &dyn Any) -> &[(EntityId, T)] {
    taken
        .downcast_ref::<Vec<(EntityId, T)>>()
        .expect("values that a pool of the same component gave out")
}

impl<T: Component> AnyPool for Pool<T> {
    fn info(&self) -> &'static TypeInfo {
        T::info()
    }
    fn is_owned(&self) -> bool {
        T::OWNED
    }
    fn members(&self) -> &Members {
        &self.members
    }
    fn add_default_if_missing(&mut self, entity: EntityId) {
        if !self.contains(entity) {
            self.insert(entity, T::default());
        }
    }
    fn read_json(&self, entity: EntityId, filter: FieldFilter) -> Option<Json> {
        self.get(entity).map(|value| value.to_json(filter))
    }
    fn default_json(&self) -> Json {
        T::default().to_json(FieldFilter::Saved)
    }
    fn patched(
        &self,
        entity: Option<EntityId>,
        patch: &Json,
        filter: FieldFilter,
    ) -> Result<Box<dyn Any>> {
        let held = entity.and_then(|entity| self.get(entity));
        let mut value = held.cloned().unwrap_or_default();
        value.patch(patch, filter)?;
        Ok(Box::new(value))
    }
    fn store(&mut self, entity: EntityId, value: Box<dyn Any>) {
        let value = value
            .downcast::<T>()
            .expect("a value of this pool's component");
        self.insert(entity, *value);
    }
    fn can_share(&self) -> bool {
        T::MOVES_ENTITY.is_some() || T::info().has_replicated_field()
    }
    fn shares(&self, entity: EntityId) -> bool {
        self.get(entity).is_some_and(|value| {
            T::info().has_replicated_field()
                || T::MOVES_ENTITY.is_some_and(|is_moving| is_moving(value))
        })
    }
    fn pack_field(&self, entity: EntityId, index: usize, writer: &mut BitWriter) {
        if let Some(value) = self.get(entity) {
            value.pack_field(index, writer);
        }
    }
    fn with_peer_values(&self, entity: EntityId, sent: &[PeerValue]) -> Option<Box<dyn Any>> {
        let value = self.get(entity).cloned().unwrap_or_default();
        Some(Box::new(unpack_checked(value, sent)?))
    }
    fn clone_empty(&self) -> Box<dyn AnyPool> {
        Box::new(Self {
            members: Members::default(),
            values: Vec::new(),
            changes: Revisions::default(),
            saved_blocks: SavedBlocks::default(),
            saved: RefCell::default(),
        })
    }
    fn save(&self) -> Rc<dyn Any> {
        let copy = |block: usize| {
            let mask = self.members.mask(block);
            (mask != 0).then(|| SavedBlock {
                mask,
                generations: self.members.generations[block].clone(),
                values: self.values[block].clone(),
            })
        };
        let count = self.members.masks.len();
        let make = || {
            let revision = |block| self.block_revision(block);
            Some(SavedPool {
                blocks: self.saved_blocks.save(count, revision, copy),
                member_revisions: self.members.revisions.clone(),
                changes: self.changes.clone(),
            })
        };
        let saved = self.saved.borrow_mut().save(self.revision(), make);
        saved.expect("a pool always has a copy")
    }
    fn restore(&mut self, saved: &dyn Any) {
        let saved = saved
            .downcast_ref::<SavedPool<T>>()
            .expect("a copy of the same component's pool");
        let mut members = Members::default();
        let mut values = Vec::with_capacity(saved.blocks.len());
        members.used_blocks = vec![0; saved.blocks.len().div_ceil(BLOCK)];
        for (index, block) in saved.blocks.iter().enumerate() {
            let Some(block) = block else {
                members.masks.push(0);
                members.generations.push(Vec::new());
                values.push(Vec::new());
                continue;
            };
            members.masks.push(block.mask);
            members.used_blocks[index / BLOCK] |= 1 << (index % BLOCK);
            members.generations.push(block.generations.clone());
            members.count += block.values.len();
            values.push(block.values.clone());
        }
        // Nothing changes before here, as a component's own `clone` can panic: queries rely on a value for each member.
        members.revisions = std::mem::take(&mut self.members.revisions);
        members.revisions.go_past(&saved.member_revisions);
        self.members = members;
        self.values = values;
        self.changes.go_past(&saved.changes);
    }
    fn remove(&mut self, entity: EntityId) {
        if let Some((block, place)) = self.members.remove(entity) {
            self.values[block].remove(place);
        }
    }
    fn clear(&mut self) {
        self.members.clear();
        self.values.clear();
    }
    fn can_move(&self) -> bool {
        T::MOVES_ENTITY.is_some()
    }
    fn moves(&self, entity: EntityId) -> bool {
        T::MOVES_ENTITY.is_some_and(|is_moving| self.get(entity).is_some_and(is_moving))
    }
    fn take_out(&mut self, entities: &[EntityId]) -> Option<TakenValues> {
        let (mut taken, mut blocks) = (Vec::new(), Vec::new());
        for &entity in entities {
            if let Some((block, place)) = self.members.remove(entity) {
                taken.push((entity, self.values[block].remove(place)));
                blocks.push(block);
            }
        }
        // Whoever crosses a large level would leave room behind in every block.
        blocks.sort_unstable();
        blocks.dedup();
        for block in blocks {
            self.values[block].shrink_to_fit();
            self.members.generations[block].shrink_to_fit();
        }
        taken.shrink_to_fit();
        (!taken.is_empty()).then(|| Box::new(taken) as TakenValues)
    }
    fn put_back(&mut self, taken: &dyn Any) {
        for (entity, value) in taken_values::<T>(taken) {
            self.insert(*entity, value.clone());
        }
    }
    fn file_form(&self) -> FileForm {
        FileForm {
            component: T::info().name,
            to_json: |taken| {
                let values = taken_values::<T>(taken).iter();
                let to_json =
                    |(entity, value): &(EntityId, T)| (*entity, value.to_json(FieldFilter::Exact));
                values.map(to_json).collect()
            },
            from_json: |values| {
                let read = values.into_iter().map(|(entity, json)| {
                    let mut value = T::default();
                    value.patch(json, FieldFilter::Exact)?;
                    Ok((entity, value))
                });
                let read: Vec<_> = read.collect::<Result<_>>()?;
                Ok(Box::new(read))
            },
            pick: |from| {
                let picked = from.iter().flat_map(|(taken, is_picked)| {
                    let values = taken_values::<T>(*taken).iter();
                    values.filter(|(entity, _)| is_picked(*entity)).cloned()
                });
                let mut picked: Vec<_> = picked.collect();
                picked.shrink_to_fit();
                Box::new(picked)
            },
            default_json: || T::default().to_json(FieldFilter::Exact),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::components::Name;

    #[test]
    fn what_is_taken_out_leaves_no_room_behind() {
        let mut pool = Pool::<Name>::default();
        let entities = (0..BLOCK as u32).map(|index| EntityId {
            index,
            generation: NonZeroU32::MIN,
        });
        let entities: Vec<_> = entities.collect();
        for &entity in &entities {
            pool.insert(entity, Name::default());
        }
        let (stays, goes) = entities.split_at(1);
        let taken = pool.take_out(goes).unwrap();
        assert_eq!(pool.values[0].capacity(), 1);
        assert_eq!(pool.members.generations[0].capacity(), 1);
        assert!(pool.contains(stays[0]));

        let one = |entity: EntityId| entity == goes[0];
        let picked = (pool.file_form().pick)(&[(&*taken as &dyn Any, &one)]);
        assert_eq!(
            picked
                .downcast_ref::<Vec<(EntityId, Name)>>()
                .unwrap()
                .capacity(),
            1
        );
    }
}
