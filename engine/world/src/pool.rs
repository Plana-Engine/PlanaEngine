//! Where the components of one type live: values side by side, found by entity through a sparse index.

use std::any::Any;
use std::cell::{Cell, OnceCell};
use std::ops::Deref;

use crate::entity::EntityId;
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
/// read it.
pub trait Component: Reflect {
    type Key: 'static;
    const OWNED: bool;
    /// Registers the component this one is the runtime state of.
    const RUNTIME_OF: Option<fn(&mut World) -> usize>;
    /// Whether the engine moves the entity because of it, so that all machines of a multiplayer game share the entity.
    const MOVES_ENTITY: Option<fn(&Self) -> bool>;
    type Write<'a>;
    fn write<'a>(stored: &'a mut Self, changes: &'a Cell<u64>) -> Self::Write<'a>;
    fn replace(stored: &mut Self, value: Self, changes: &Cell<u64>);
}

pub trait ByValue: Component + PartialEq {}
pub trait GameReadable: Component {}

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

/// A component written by value: a value equal to the stored one is no change.
pub struct Tracked<'a, T> {
    stored: &'a mut T,
    changes: &'a Cell<u64>,
}

impl<'a, T: PartialEq> Tracked<'a, T> {
    pub fn new(stored: &'a mut T, changes: &'a Cell<u64>) -> Self {
        Self { stored, changes }
    }
    pub fn set(&mut self, value: T) {
        if *self.stored != value {
            *self.stored = value;
            self.changes.set(self.changes.get() + 1);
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

const PAGE: usize = 1024;
const NONE: u32 = u32::MAX;

/// Which entities have the component, and at which place its value is.
#[derive(Clone, Default)]
pub struct Members {
    dense: Vec<EntityId>,
    pages: Vec<Option<Box<[u32; PAGE]>>>,
    revision: u64,
    /// `None` in it: `dense` is in order already.
    ordered: OnceCell<Option<Vec<EntityId>>>,
}

impl Members {
    pub fn dense(&self) -> &[EntityId] {
        &self.dense
    }

    /// By index, whatever order they were added in.
    pub fn ordered(&self) -> &[EntityId] {
        let sorted = self.ordered.get_or_init(|| {
            (!self.dense.is_sorted()).then(|| {
                let mut sorted = self.dense.clone();
                sorted.sort_unstable();
                sorted
            })
        });
        sorted.as_deref().unwrap_or(&self.dense)
    }

    pub fn place_of(&self, entity: EntityId) -> Option<usize> {
        let index = entity.index as usize;
        let place = self.pages.get(index / PAGE)?.as_ref()?[index % PAGE] as usize;
        (self.dense.get(place) == Some(&entity) && entity.is_valid()).then_some(place)
    }

    fn changed(&mut self) {
        self.revision += 1;
        self.ordered.take();
    }

    fn set_place(&mut self, entity: EntityId, place: u32) {
        let index = entity.index as usize;
        if index / PAGE >= self.pages.len() {
            self.pages.resize(index / PAGE + 1, None);
        }
        self.pages[index / PAGE].get_or_insert_with(|| Box::new([NONE; PAGE]))[index % PAGE] =
            place;
    }

    fn push(&mut self, entity: EntityId) {
        self.set_place(
            entity,
            u32::try_from(self.dense.len()).expect("fewer than 2^32 entities"),
        );
        self.dense.push(entity);
        self.changed();
    }

    /// The last member takes the free place, as `Vec::swap_remove` does with the values.
    fn swap_remove(&mut self, place: usize) {
        let gone = self.dense.swap_remove(place);
        if let Some(&moved) = self.dense.get(place) {
            self.set_place(
                moved,
                u32::try_from(place).expect("fewer than 2^32 entities"),
            );
        }
        self.set_place(gone, NONE);
        self.changed();
    }
}

#[derive(Default)]
pub struct Pool<T> {
    members: Members,
    values: Vec<T>,
    changes: Cell<u64>,
}

impl<T: Component> Pool<T> {
    pub fn members(&self) -> &Members {
        &self.members
    }
    pub fn values(&self) -> &[T] {
        &self.values
    }
    /// Goes on with every added, removed or (for a component written by value) changed one.
    pub fn revision(&self) -> u64 {
        self.members.revision + self.changes.get()
    }
    pub fn get(&self, entity: EntityId) -> Option<&T> {
        self.members
            .place_of(entity)
            .map(|place| &self.values[place])
    }
    pub fn get_mut(&mut self, entity: EntityId) -> Option<T::Write<'_>> {
        let place = self.members.place_of(entity)?;
        Some(T::write(&mut self.values[place], &self.changes))
    }
    pub fn insert(&mut self, entity: EntityId, value: T) {
        assert!(
            entity.is_valid(),
            "cannot add {} to an entity id that names none",
            T::NAME
        );
        if let Some(place) = self.members.place_of(entity) {
            T::replace(&mut self.values[place], value, &self.changes);
        } else {
            self.members.push(entity);
            self.values.push(value);
        }
    }
    pub fn view(&self) -> (&Members, &[T]) {
        (&self.members, &self.values)
    }
    pub fn view_mut(&mut self) -> (&Members, &mut [T], &Cell<u64>) {
        (&self.members, &mut self.values, &self.changes)
    }
}

/// A pool of a component type that is known only while the program runs.
pub trait AnyPool: Any {
    fn info(&self) -> &'static TypeInfo;
    /// Engine state that only its module writes.
    fn is_owned(&self) -> bool;
    fn members(&self) -> &Members;
    fn membership_revision(&self) -> u64;
    fn add_default_if_missing(&mut self, entity: EntityId);
    fn read_json(&self, entity: EntityId, filter: FieldFilter) -> Option<Json>;
    fn default_json(&self) -> Json;
    /// The entity's value, or the default one, with the patch applied; `store` takes it.
    fn patched(&self, entity: EntityId, patch: &Json, filter: FieldFilter) -> Result<Box<dyn Any>>;
    fn store(&mut self, entity: EntityId, value: Box<dyn Any>);
    fn clone_empty(&self) -> Box<dyn AnyPool>;
    fn clone_full(&self) -> Box<dyn AnyPool>;
    /// Takes the members and values of a saved copy; the revisions still go on, so that caches notice.
    fn restore_from(&mut self, saved: &dyn AnyPool);
    fn remove(&mut self, entity: EntityId);
    fn clear(&mut self);

    /// Whether some values of the component make their entity one that all machines of a multiplayer game share.
    fn can_share(&self) -> bool;
    fn shares(&self, entity: EntityId) -> bool;
    /// Writes a field that has a `FieldInfo::replication`.
    fn pack_field(&self, entity: EntityId, index: usize, writer: &mut BitWriter);
    /// The entity's value, or the default one, with what another machine sent; `store` takes it.
    fn with_peer_values(&self, entity: EntityId, sent: &[PeerValue]) -> Option<Box<dyn Any>>;

    fn len(&self) -> usize {
        self.members().dense().len()
    }
    fn is_empty(&self) -> bool {
        self.len() == 0
    }
    fn contains(&self, entity: EntityId) -> bool {
        self.members().place_of(entity).is_some()
    }
    /// Whether a person or an agent may add, change and remove it on an entity.
    fn is_editable(&self) -> bool {
        !self.is_owned() && !self.info().fixed_at_spawn
    }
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
    fn membership_revision(&self) -> u64 {
        self.members.revision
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
    fn patched(&self, entity: EntityId, patch: &Json, filter: FieldFilter) -> Result<Box<dyn Any>> {
        let mut value = self.get(entity).cloned().unwrap_or_default();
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
            changes: Cell::default(),
        })
    }
    fn clone_full(&self) -> Box<dyn AnyPool> {
        Box::new(Self {
            members: self.members.clone(),
            values: self.values.clone(),
            changes: self.changes.clone(),
        })
    }
    fn restore_from(&mut self, saved: &dyn AnyPool) {
        let saved = (saved as &dyn Any)
            .downcast_ref::<Self>()
            .expect("a copy of the same component's pool");
        // Copied before anything changes, as a component's own `clone` can panic: queries rely on a value for each member.
        let values = saved.values.clone();
        let revision = self.members.revision;
        self.members = saved.members.clone();
        self.members.revision = revision + 1;
        self.values = values;
        self.changes.set(self.changes.get() + 1);
    }
    fn remove(&mut self, entity: EntityId) {
        if let Some(place) = self.members.place_of(entity) {
            self.members.swap_remove(place);
            self.values.swap_remove(place);
        }
    }
    fn clear(&mut self) {
        self.members = Members {
            revision: self.members.revision,
            ..Members::default()
        };
        self.members.changed();
        self.values.clear();
    }
}
