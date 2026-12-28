//! Changes that a system asks for and that the world makes once no system runs.

use std::cell::{Ref, RefCell};
use std::marker::PhantomData;

use super::{Entities, World};
use crate::components::Replicated;
use crate::entity::{EntityId, EntityRef};
use crate::pool::{Component, GameReadable, Open};
use crate::prefab::{PendingSpawn, SpawnOptions};
use plana_core::asset_path::PrefabPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use rustc_hash::FxHashMap;

/// What a command acts on, looked up when the commands apply: the `EntityRef` of a prefab spawned in this tick works
/// before the prefab has an `EntityId`. A target gone by then is skipped.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    Id(EntityId),
    Ref(EntityRef),
}
impl From<EntityId> for Target {
    fn from(entity: EntityId) -> Self {
        Self::Id(entity)
    }
}
impl From<EntityRef> for Target {
    fn from(reference: EntityRef) -> Self {
        Self::Ref(reference)
    }
}

struct Edit {
    target: Target,
    component: &'static str,
    adds: bool,
    apply: Box<dyn FnOnce(&mut World, EntityId)>,
}

#[derive(Default)]
pub struct CommandQueue {
    spawns: Vec<PendingSpawn>,
    edits: Vec<Edit>,
    despawns: Vec<Target>,
}

impl CommandQueue {
    pub(super) fn is_empty(&self) -> bool {
        self.spawns.is_empty() && self.edits.is_empty() && self.despawns.is_empty()
    }
}

/// The commands of `World::commands`: they change every component that is not engine state.
pub enum Anything {}

/// That a system may insert and remove `T`: `W` lists it. `Place` is where, for the compiler only.
#[diagnostic::on_unimplemented(message = "`Commands<{Self}>` does not list `{T}`")]
pub trait Includes<T, Place> {}
impl<T> Includes<T, ()> for Anything {}

macro_rules! includes {
    ($($all:tt: $($place:literal $one:ident),*;)*) => { $($(includes!(@one $all $place $one);)*)* };
    (@one ($($all:ident)*) $place:literal $one:ident) => {
        impl<$($all),*> Includes<$one, [(); $place]> for ($($all,)*) {}
    };
}
includes! {
    (A): 1 A;
    (A B): 1 A, 2 B;
    (A B C): 1 A, 2 B, 3 C;
    (A B C D): 1 A, 2 B, 3 C, 4 D;
    (A B C D E): 1 A, 2 B, 3 C, 4 D, 5 E;
    (A B C D E F): 1 A, 2 B, 3 C, 4 D, 5 E, 6 F;
}

/// `W` lists the components that it inserts and removes: `Commands<(Health, Shield)>`.
pub struct Commands<'w, W = ()> {
    entities: &'w Entities,
    queue: &'w RefCell<CommandQueue>,
    writes: PhantomData<W>,
}

impl<'w, W> Commands<'w, W> {
    pub(super) fn new(entities: &'w Entities, queue: &'w RefCell<CommandQueue>) -> Self {
        Self {
            entities,
            queue,
            writes: PhantomData,
        }
    }

    /// The reference is good at once; the entity is there once the commands apply.
    pub fn spawn_prefab(&self, prefab: &PrefabPath, options: SpawnOptions) -> EntityRef {
        let root = self.entities.take_seeded_uuid();
        self.queue.borrow_mut().spawns.push(PendingSpawn {
            prefab: prefab.clone(),
            root,
            options,
        });
        EntityRef::to(root)
    }

    /// `None` once the prefab is in the world, and for an entity that no queued spawn makes.
    pub fn find_pending_spawn(&self, root: &EntityRef) -> Option<Ref<'w, SpawnOptions>> {
        let find =
            |queue: &'_ CommandQueue| queue.spawns.iter().position(|spawn| spawn.root == root.id);
        let queue = self.queue.borrow();
        let place = find(&queue)?;
        Some(Ref::map(queue, |queue| &queue.spawns[place].options))
    }

    pub fn despawn(&self, target: impl Into<Target>) {
        self.queue.borrow_mut().despawns.push(target.into());
    }

    pub fn insert<T: Component<Key = Open> + GameReadable, Place>(
        &self,
        target: impl Into<Target>,
        value: T,
    ) where
        W: Includes<T, Place>,
    {
        self.edit::<T>(target.into(), true, move |world, entity| {
            world.insert(entity, value);
        });
    }

    pub fn remove<T: Component<Key = Open> + GameReadable, Place>(&self, target: impl Into<Target>)
    where
        W: Includes<T, Place>,
    {
        self.edit::<T>(target.into(), false, super::World::remove::<T>);
    }

    /// `insert` for who knows the component by name only. The fields were checked before.
    pub(crate) fn insert_fields(
        &self,
        target: impl Into<Target>,
        component: &'static str,
        fields: Json,
    ) {
        self.queue.borrow_mut().edits.push(Edit {
            target: target.into(),
            component,
            adds: true,
            apply: Box::new(move |world, entity| {
                let mut components = Json::object();
                components.set(component, fields);
                if let Err(error) =
                    world.patch_components_json(entity, &components, FieldFilter::All)
                {
                    log::error!("{component} was not added: {error}");
                }
            }),
        });
    }

    pub(crate) fn remove_named(&self, target: impl Into<Target>, component: &'static str) {
        self.queue.borrow_mut().edits.push(Edit {
            target: target.into(),
            component,
            adds: false,
            apply: Box::new(move |world, entity| {
                if let Err(error) = world.remove_components_by_name(entity, &[component.to_owned()])
                {
                    log::error!("{component} was not removed: {error}");
                }
            }),
        });
    }

    fn edit<T: Component>(
        &self,
        target: Target,
        adds: bool,
        apply: impl FnOnce(&mut World, EntityId) + 'static,
    ) {
        let edit = Edit {
            target,
            component: T::NAME,
            adds,
            apply: Box::new(apply),
        };
        self.queue.borrow_mut().edits.push(edit);
    }
}

impl World {
    pub fn commands(&self) -> Commands<'_, Anything> {
        Commands::new(&self.entities, &self.commands)
    }

    fn find_target(&self, target: Target) -> Option<EntityId> {
        match target {
            Target::Id(entity) => Some(entity).filter(|&entity| self.entities.is_alive(entity)),
            Target::Ref(reference) => self.entities.resolve(&reference),
        }
    }

    pub fn apply_commands(&mut self) {
        let spawns_prefabs = !self.commands.get_mut().spawns.is_empty();
        self.spawn_pending();
        self.apply_edits();
        self.despawn_pending();
        if spawns_prefabs {
            self.sync_transforms();
        }
    }

    fn spawn_pending(&mut self) {
        // What sets up a root may queue further spawns.
        while !self.commands.get_mut().spawns.is_empty() {
            for spawn in std::mem::take(&mut self.commands.get_mut().spawns) {
                let made = match self.spawn_prefab_at_runtime(spawn) {
                    Ok(made) => made,
                    Err(refused) => {
                        log::error!("Prefab spawn refused, nothing spawned: {refused}");
                        continue;
                    }
                };
                let comes_from_host = !self.entities.is_host()
                    && made.iter().any(|&entity| self.must_be_shared(entity));
                if comes_from_host {
                    made.into_iter().for_each(|entity| self.despawn_one(entity));
                }
            }
        }
    }

    /// Gives every entity of the new instance.
    pub(super) fn spawn_prefab_at_runtime(&mut self, spawn: PendingSpawn) -> Result<Vec<EntityId>> {
        let root = spawn.root;
        self.spawn_prefab_now(spawn)?;
        let root = self
            .entities
            .find_by_uuid(root)
            .expect("the root that was just spawned");
        let mut members = self.prefab_instance_members(root);
        members.extend(self.entities.uuid(root));
        let made: Vec<_> = members
            .into_iter()
            .filter_map(|member| self.entities.find_by_uuid(member))
            .collect();
        for &entity in &made {
            self.mark_spawned_at_runtime(entity);
        }
        Ok(made)
    }

    fn apply_edits(&mut self) {
        let mut groups: Vec<(EntityId, Vec<Edit>)> = Vec::new();
        let mut group_of: FxHashMap<EntityId, usize> = FxHashMap::default();
        for edit in std::mem::take(&mut self.commands.get_mut().edits) {
            let Some(entity) = self.find_target(edit.target) else {
                continue;
            };
            if self.is_edit_left_to_host(entity, edit.component, edit.adds) {
                continue;
            }
            let group = *group_of.entry(entity).or_insert_with(|| {
                groups.push((entity, Vec::new()));
                groups.len() - 1
            });
            groups[group].1.push(edit);
        }
        for (entity, edits) in groups {
            let mut held = self.component_names(entity);
            for edit in &edits {
                if edit.adds {
                    held.insert(edit.component);
                } else {
                    held.remove(edit.component);
                }
            }
            match self.check_rules(&held) {
                Ok(()) => edits
                    .into_iter()
                    .for_each(|edit| (edit.apply)(self, entity)),
                Err(errors) => {
                    let uuid = self.entities.expect_uuid(entity);
                    log::error!(
                        "Component edits on entity {uuid} refused, nothing changed: {errors}"
                    );
                }
            }
        }
    }

    fn despawn_pending(&mut self) {
        let despawns = std::mem::take(&mut self.commands.get_mut().despawns);
        let mut doomed = Vec::new();
        for target in despawns {
            let Some(entity) = self.find_target(target) else {
                continue;
            };
            if !self.is_left_to_host(entity) {
                doomed.push(entity);
            } else if let Some(shared) = self.get_mut::<Replicated>(entity) {
                shared.despawned_here = true;
            }
        }
        doomed.sort_unstable();
        doomed.dedup();
        for entity in self.with_descendants(&doomed) {
            self.despawn_one(entity);
        }
    }
}
