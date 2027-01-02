//! Entities, their components, resources, and the requests and messages of a tick.

pub mod commands;
pub mod entities;
pub mod events;
pub mod params;
mod parking;
pub mod resources;
mod rules;
pub mod sharing;
mod snapshot;
mod table;
pub(crate) mod transform_sync;
pub mod tuning;

use std::any::{Any, TypeId};
use std::cell::{Cell, RefCell};
use std::collections::BTreeSet;

pub use commands::{Commands, Target};
pub use entities::{Entities, HOST_PEER};
pub use events::{Message, Request, SharedBy};
pub use parking::{ParkedEntities, ParkedFiles};
pub use resources::{GameField, GameResource, OnSceneLoad, Resource, Service};
pub use sharing::{LastValues, PeerEdit, PeerValue};
pub use snapshot::{CopiedAhead, Snapshot};
pub use tuning::{Tuning, TuningOwner, TuningSlot};

use crate::changes::SeenChanges;
use crate::components::{
    ChildOf, GlobalTransform, GlobalVisibility, Name, Replicated, RuntimeKey, RuntimeSpawned,
    Transform, Visibility, VisibilityMode, register_world_components,
};
use crate::debug_draw::DebugDraw;
use crate::entity::EntityId;
use crate::pool::{AnyPool, Component, Open, Pool};
use crate::prefab::PrefabLibrary;
use crate::query::{Query, QueryFilter, ReadOnlyQueryData};
use crate::view_model::ViewModelSlot;
pub use commands::CommandQueue;
use params::{SystemParam, WorldParts};
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect as _, TypeInfo};
use plana_core::uuid::Uuid;
use rustc_hash::{FxHashMap, FxHashSet};
use table::Table;

crate::write_key! {
    /// Of the world module, which computes the global transforms.
    pub WorldKey;
}
pub(crate) const WORLD_WRITE: WorldKey = WorldKey(());

/// `SyncTransforms` stops at this many parents.
pub const MAX_PARENT_DEPTH: u32 = 8;
const DEFAULT_SEED: u64 = 0x504C_414E_415F_5732;

pub struct World {
    pub scene_name: String,
    /// The game that the scene cannot be played without.
    pub required_game_module: Option<String>,
    pub prefabs: PrefabLibrary,
    entities: Entities,
    pools: Table<dyn AnyPool>,
    pools_by_name: FxHashMap<&'static str, usize>,
    game_components: BTreeSet<&'static str>,
    /// For each pool, the pools of the engine state that comes and goes with its components.
    followers: Vec<Vec<usize>>,
    checked_revision: u64,
    checked_changes: SeenChanges,
    resources: Table<dyn resources::AnyResource>,
    game_resources: Vec<resources::GameResourceSlot>,
    pub(crate) view_models: Vec<ViewModelSlot>,
    pub(crate) is_running_system: Cell<bool>,
    tunings: Vec<tuning::TuningSlot>,
    events: Table<dyn events::AnyQueue>,
    commands: RefCell<CommandQueue>,
    /// The pools of the components that can make their entity one that all machines share.
    sharing_pools: Vec<usize>,
    kept_last_values: Option<Vec<LastValues>>,
}

impl Default for World {
    fn default() -> Self {
        Self::new(DEFAULT_SEED)
    }
}

impl World {
    pub fn new(seed: u64) -> Self {
        let mut world = Self {
            scene_name: String::from("untitled"),
            required_game_module: None,
            prefabs: PrefabLibrary::default(),
            entities: Entities::new(seed),
            pools: Table::default(),
            pools_by_name: FxHashMap::default(),
            game_components: BTreeSet::new(),
            followers: Vec::new(),
            checked_revision: 0,
            checked_changes: SeenChanges::default(),
            resources: Table::default(),
            game_resources: Vec::new(),
            view_models: Vec::new(),
            is_running_system: Cell::new(false),
            tunings: Vec::new(),
            events: Table::default(),
            commands: RefCell::default(),
            sharing_pools: Vec::new(),
            kept_last_values: None,
        };
        register_world_components(&mut world);
        world.forget_synced_transforms();
        world.set_service(DebugDraw::default());
        world
    }

    pub fn entities(&self) -> &Entities {
        &self.entities
    }
    pub fn set_seed(&mut self, seed: u64) {
        self.entities.seed = seed;
    }
    /// Which machine of a multiplayer game this is. The UUIDs of what it spawns differ from every other machine's.
    pub fn set_local_peer(&mut self, peer: u32) {
        self.entities.local_peer = peer;
    }
    pub fn uuid_counter(&self) -> u64 {
        self.entities.uuid_counter.get()
    }
    pub fn set_uuid_counter(&mut self, counter: u64) {
        self.entities.uuid_counter.set(counter);
    }
    pub fn visited_entity_count(&self) -> u64 {
        self.entities.visited.get()
    }
    /// Another machine moves it; here it only follows.
    pub fn is_steered_elsewhere(&self, entity: EntityId) -> bool {
        self.get::<Replicated>(entity)
            .is_some_and(|shared| shared.owner_peer != self.entities.local_peer)
    }

    // Entities

    pub fn spawn(&mut self, name: &str) -> EntityId {
        let uuid = self.entities.take_seeded_uuid();
        self.spawn_with_uuid(name, uuid)
            .expect("a UUID that was just found to be free")
    }

    /// `None` when the UUID is not valid or in use.
    pub fn spawn_with_uuid(&mut self, name: &str, uuid: Uuid) -> Option<EntityId> {
        let entity = self.entities.spawn(uuid)?;
        if !name.is_empty() {
            self.insert(
                entity,
                Name {
                    name: name.to_owned(),
                },
            );
        }
        Some(entity)
    }

    /// For an entity that no save of the scene file writes. `None` when the UUID is not valid or in use.
    pub fn spawn_at_runtime(
        &mut self,
        _key: &RuntimeKey,
        name: &str,
        uuid: Uuid,
    ) -> Option<EntityId> {
        let entity = self.spawn_with_uuid(name, uuid)?;
        self.mark_spawned_at_runtime(entity);
        Some(entity)
    }
    pub(crate) fn mark_spawned_at_runtime(&mut self, entity: EntityId) {
        self.add(entity, RuntimeSpawned::default());
    }
    pub fn is_spawned_at_runtime(&self, entity: EntityId) -> bool {
        self.has::<RuntimeSpawned>(entity)
    }

    /// Also despawns everything under it.
    pub fn despawn(&mut self, entity: EntityId) {
        for member in self.with_descendants(&[entity]) {
            self.despawn_one(member);
        }
    }

    fn despawn_one(&mut self, entity: EntityId) {
        self.note_last_values(entity);
        for pool in self.pools.iter_mut() {
            pool.remove(entity);
        }
        self.entities.despawn(entity);
    }

    /// The living ones of the entities given, and everything under any of them once.
    pub fn with_descendants(&self, roots: &[EntityId]) -> Vec<EntityId> {
        let mut found: Vec<_> = roots
            .iter()
            .copied()
            .filter(|&root| self.entities.is_alive(root))
            .collect();
        let mut included: FxHashSet<Uuid> = found
            .iter()
            .filter_map(|&entity| self.entities.uuid(entity))
            .collect();
        if found.is_empty() {
            return found;
        }
        let links = self.query::<(EntityId, &ChildOf)>();
        loop {
            let level: Vec<_> = links
                .iter()
                .filter(|(_, child_of)| {
                    child_of
                        .parent
                        .is_some_and(|parent| included.contains(&parent.id))
                })
                .filter_map(|(entity, _)| Some((entity, self.entities.uuid(entity)?)))
                .filter(|(_, uuid)| !included.contains(uuid))
                .collect();
            if level.is_empty() {
                return found;
            }
            for (entity, uuid) in level {
                included.insert(uuid);
                found.push(entity);
            }
        }
    }

    /// Takes everything out; what is registered stays registered. The UUIDs go on, so a link that something kept never
    /// finds a stranger.
    pub fn clear(&mut self) {
        self.pools.iter_mut().for_each(AnyPool::clear);
        self.entities.clear();
        self.commands.take();
        self.events.iter_mut().for_each(events::AnyQueue::clear);
        if let Some(debug_draw) = self.service_mut::<DebugDraw>() {
            debug_draw.clear();
        }
        for reset in self
            .game_resources
            .iter()
            .map(|slot| slot.reset)
            .collect::<Vec<_>>()
        {
            reset(self);
        }
    }

    pub fn find_by_name(&self, name: &str) -> Option<EntityId> {
        if name.is_empty() {
            return None;
        }
        self.query::<(EntityId, &Name)>()
            .into_iter()
            .find(|(_, stored)| stored.name == name)
            .map(|(entity, _)| entity)
    }

    /// The entity it is attached to.
    pub fn parent_of(&self, entity: EntityId) -> Option<EntityId> {
        self.entities.resolve(&self.get::<ChildOf>(entity)?.parent)
    }

    /// What the engine moves because of a component whose type says so.
    pub fn list_movers(&self) -> BTreeSet<EntityId> {
        let pools = self.sharing_pools.iter().map(|&place| self.pools.at(place));
        let movers = pools.filter(|pool| pool.can_move()).flat_map(|pool| {
            let members = pool.members().iter();
            members.filter(|&entity| pool.moves(entity))
        });
        movers.collect()
    }

    pub fn name_of(&self, entity: EntityId) -> &str {
        self.get::<Name>(entity).map_or("", |name| &name.name)
    }

    /// `wanted`, or with the first number that makes it a name no entity has: "Cube", "Cube 2", "Cube 3".
    pub fn make_unique_name(&self, wanted: &str) -> String {
        if self.find_by_name(wanted).is_none() {
            return wanted.to_owned();
        }
        let without_number = wanted.trim_end_matches(|digit: char| digit.is_ascii_digit());
        let base = match without_number.strip_suffix(' ') {
            Some(base) if !base.is_empty() && without_number.len() < wanted.len() => base,
            _ => wanted,
        };
        (2..)
            .map(|number: u32| format!("{base} {number}"))
            .find(|name| self.find_by_name(name).is_none())
            .expect("fewer entities than numbers")
    }

    // Components

    /// The place of the component's pool; makes it when it is not there yet.
    pub fn register<T: Component>(&mut self) -> usize {
        let id = TypeId::of::<T>();
        if let Some(place) = self.pools.place(id) {
            return place;
        }
        let input = T::RUNTIME_OF.map(|register| register(self));
        let place = self.add_pool(id, Box::<Pool<T>>::default());
        if let Some(input) = input {
            self.add_follower(input, place);
        }
        place
    }

    /// A component of the game, whose prefabs say what a save does with them.
    pub fn register_game_component<T: Component>(&mut self) {
        self.register::<T>();
        self.game_components.insert(T::NAME);
    }
    pub fn game_components(&self) -> &BTreeSet<&'static str> {
        &self.game_components
    }

    /// Only for `Component::RUNTIME_OF`.
    pub fn register_component<T: Component>(&mut self) -> usize {
        self.register::<T>()
    }

    fn add_pool(&mut self, id: TypeId, pool: Box<dyn AnyPool>) -> usize {
        let name = pool.info().name;
        let can_share = sharing::can_share(&*pool);
        let place = self.pools.insert(id, pool);
        if can_share {
            self.sharing_pools.push(place);
        }
        let taken = self.pools_by_name.insert(name, place);
        assert!(
            taken.is_none(),
            "component name '{name}' is registered under two types: rename one"
        );
        self.followers.push(Vec::new());
        place
    }

    fn add_follower(&mut self, input: usize, runtime: usize) {
        self.followers[input].push(runtime);
        for entity in self.pools.at(input).members().iter().collect::<Vec<_>>() {
            self.pools.at_mut(runtime).add_default_if_missing(entity);
        }
    }

    pub(crate) fn pool<T: Component>(&self) -> Option<&Pool<T>> {
        (self.pools.get(TypeId::of::<T>())? as &dyn Any).downcast_ref()
    }
    fn pool_mut<T: Component>(&mut self) -> Option<&mut Pool<T>> {
        (self.pools.get_mut(TypeId::of::<T>())? as &mut dyn Any).downcast_mut()
    }

    /// To read; a query that writes comes from `split`.
    pub fn query<D: ReadOnlyQueryData>(&self) -> Query<'_, D> {
        Query::from_world(self)
    }
    pub fn query_filtered<D: ReadOnlyQueryData, F: QueryFilter>(&self) -> Query<'_, D, F> {
        Query::from_world(self)
    }

    /// Several parts of the world at once, as a system gets them: `world.split::<(Query<&A>, Query<&mut B>)>()`.
    pub fn split<P: SystemParam<Open>>(&mut self) -> P::Item<'_> {
        P::take(&mut self.parts())
    }
    /// The same with what the key opens.
    pub fn split_with<K, P: SystemParam<K>>(&mut self, _key: &K) -> P::Item<'_> {
        P::take(&mut self.parts())
    }
    pub(crate) fn parts(&mut self) -> WorldParts<'_> {
        WorldParts {
            entities: &self.entities,
            scene_name: &self.scene_name,
            commands: &self.commands,
            pools: self.pools.loan(),
            resources: self.resources.loan(),
            events: self.events.loan(),
        }
    }

    pub fn has<T: Component>(&self, entity: EntityId) -> bool {
        self.get::<T>(entity).is_some()
    }
    pub fn get<T: Component>(&self, entity: EntityId) -> Option<&T> {
        self.pool::<T>()?.get(entity)
    }
    /// For a caller that has nothing to go on with when the component is not there.
    #[track_caller]
    pub fn expect<T: Component>(&self, entity: EntityId) -> &T {
        self.get(entity)
            .unwrap_or_else(|| panic!("{}", self.describe_missing(entity, T::NAME)))
    }
    pub fn describe_missing(&self, entity: EntityId, component: &str) -> String {
        match self.entities.uuid(entity) {
            Some(uuid) => format!(
                "entity '{}' ({uuid}) has no {component}",
                self.name_of(entity)
            ),
            None => format!("{component} was asked of an entity that is gone ({entity:?})"),
        }
    }
    pub fn get_mut<T: Component<Key = Open>>(&mut self, entity: EntityId) -> Option<T::Write<'_>> {
        self.pool_mut::<T>()?.get_mut(entity)
    }
    pub fn get_mut_with<T: Component>(
        &mut self,
        _key: &T::Key,
        entity: EntityId,
    ) -> Option<T::Write<'_>> {
        self.pool_mut::<T>()?.get_mut(entity)
    }

    /// Adds the component, or replaces the one that is there.
    pub fn insert<T: Component<Key = Open>>(&mut self, entity: EntityId, value: T) {
        self.add(entity, value);
    }
    pub fn insert_with<T: Component>(&mut self, _key: &T::Key, entity: EntityId, value: T) {
        self.add(entity, value);
    }
    pub fn remove<T: Component<Key = Open>>(&mut self, entity: EntityId) {
        self.take_off::<T>(entity);
    }
    pub fn remove_with<T: Component>(&mut self, _key: &T::Key, entity: EntityId) {
        self.take_off::<T>(entity);
    }
    /// The component, added with its default when it is missing.
    pub fn get_or_add<T: Component<Key = Open>>(&mut self, entity: EntityId) -> T::Write<'_> {
        if !self.has::<T>(entity) {
            self.add(entity, T::default());
        }
        self.get_mut::<T>(entity)
            .expect("a component that was just added")
    }

    #[track_caller]
    fn add<T: Component>(&mut self, entity: EntityId, value: T) {
        assert!(
            self.entities.is_alive(entity),
            "{} is added to an entity that is not alive",
            T::NAME
        );
        let place = self.register::<T>();
        self.pool_mut::<T>()
            .expect("a pool that was just registered")
            .insert(entity, value);
        self.after_change(place, entity);
    }
    fn take_off<T: Component>(&mut self, entity: EntityId) {
        if let Some(place) = self.pools.place(TypeId::of::<T>()) {
            self.pools.at_mut(place).remove(entity);
            self.after_change(place, entity);
        }
    }

    /// Brings along what the engine keeps with a component that was added or removed.
    fn after_change(&mut self, place: usize, entity: EntityId) {
        self.match_followers(place, entity);
        if self.pools.place(TypeId::of::<Transform>()) == Some(place) {
            self.match_global_transform(entity);
        }
    }

    fn match_followers(&mut self, input: usize, entity: EntityId) {
        let has_input = self.pools.at(input).contains(entity);
        for &runtime in &self.followers[input] {
            let pool = self.pools.at_mut(runtime);
            if has_input {
                pool.add_default_if_missing(entity);
            } else {
                pool.remove(entity);
            }
        }
    }

    fn match_global_transform(&mut self, entity: EntityId) {
        match self.get::<Transform>(entity).cloned() {
            None => {
                self.take_off::<GlobalTransform>(entity);
                self.take_off::<GlobalVisibility>(entity);
            }
            Some(transform) => {
                if !self.has::<GlobalTransform>(entity) {
                    self.add(entity, GlobalTransform::of_root(&transform));
                }
                if !self.has::<GlobalVisibility>(entity) {
                    let own = self.get::<Visibility>(entity);
                    let visible = own.is_none_or(|own| own.value != VisibilityMode::Hidden);
                    self.add(entity, GlobalVisibility { visible });
                }
            }
        }
    }

    pub fn pool_by_name(&self, name: &str) -> Option<&dyn AnyPool> {
        self.pools_by_name
            .get(name)
            .map(|&place| self.pools.at(place))
    }

    /// Of every registered component, by name.
    pub fn component_types(&self) -> Vec<&'static TypeInfo> {
        let mut types: Vec<_> = self.pools.iter().map(AnyPool::info).collect();
        types.sort_by_key(|info| info.name);
        types
    }

    /// The pools of the components that the entity has, by name.
    pub fn pools_of(&self, entity: EntityId) -> Vec<&dyn AnyPool> {
        let mut pools: Vec<_> = self
            .pools
            .iter()
            .filter(|pool| pool.contains(entity))
            .collect();
        pools.sort_by_key(|pool| pool.info().name);
        pools
    }

    /// Makes `target` know every component that this world knows.
    pub fn register_components_in(&self, target: &mut World) {
        let first_new = target.followers.len();
        let mut ids: Vec<_> = self.pools.ids().collect();
        ids.sort_by_key(|&(_, place)| place);
        let places: Vec<_> = ids
            .iter()
            .map(|&(id, place)| {
                target
                    .pools
                    .place(id)
                    .unwrap_or_else(|| target.add_pool(id, self.pools.at(place).clone_empty()))
            })
            .collect();
        for (input, followers) in self.followers.iter().enumerate() {
            for &runtime in followers
                .iter()
                .filter(|&&runtime| places[runtime] >= first_new)
            {
                target.add_follower(places[input], places[runtime]);
            }
        }
    }

    // JSON

    pub fn entity_to_json(&self, entity: EntityId, filter: FieldFilter) -> Json {
        let Some(uuid) = self.entities.uuid(entity) else {
            return Json::Null;
        };
        let mut components = Json::object();
        for pool in self.pools_of(entity) {
            let info = pool.info();
            if info.name == Name::NAME || (info.runtime_only && filter == FieldFilter::Saved) {
                continue;
            }
            if let Some(values) = pool.read_json(entity, filter) {
                components.set(info.name, values);
            }
        }
        json_object! { "uuid": uuid.to_string(), "name": self.name_of(entity), "components": components }
    }

    fn authored_pool(&self, name: &str) -> Result<usize> {
        let Some(&place) = self.pools_by_name.get(name) else {
            return Err(Error::not_found(format!("unknown component type '{name}'")));
        };
        if self.pools.at(place).is_owned() {
            return Err(Error::refused(format!(
                "{name} is engine state only its module changes; send that module a request instead \
                     (world_send_request)"
            )));
        }
        Ok(place)
    }

    fn engine_state_pool(&self, name: &str) -> Result<usize> {
        let place = self
            .pools_by_name
            .get(name)
            .copied()
            .filter(|&place| self.pools.at(place).is_owned());
        place.ok_or_else(|| Error::invalid(format!("'{name}' is not engine state")))
    }

    /// Every component with its patch applied to the entity's values, or to the defaults.
    fn patched(
        &self,
        entity: Option<EntityId>,
        components: &Json,
        filter: FieldFilter,
        find: fn(&Self, &str) -> Result<usize>,
    ) -> Result<Vec<(usize, Box<dyn Any>)>> {
        let patch = |(name, patch): (&String, &Json)| {
            let place = find(self, name)?;
            Ok((place, self.pools.at(place).patched(entity, patch, filter)?))
        };
        components.members().iter().map(patch).collect()
    }

    fn check_alive(&self, entity: EntityId) -> Result<()> {
        if self.entities.is_alive(entity) {
            return Ok(());
        }
        Err(Error::not_found("target entity is not alive"))
    }

    /// Whether the components can be patched like this, on the entity or (without one) on a new one.
    pub fn check_components_json(
        &self,
        entity: Option<EntityId>,
        components: &Json,
        filter: FieldFilter,
    ) -> Result<()> {
        if let Some(entity) = entity {
            self.check_alive(entity)?;
        }
        if !components.is_object() {
            plana_core::bail!("'components' must be a JSON object");
        }
        self.patched(entity, components, filter, Self::authored_pool)
            .map(|_| ())
    }

    /// Changes all of the components, or none when one patch is refused.
    pub fn patch_components_json(
        &mut self,
        entity: EntityId,
        components: &Json,
        filter: FieldFilter,
    ) -> Result<()> {
        self.check_alive(entity)?;
        if !components.is_object() {
            plana_core::bail!("'components' must be a JSON object");
        }
        let patched = self.patched(Some(entity), components, filter, Self::authored_pool)?;
        let changed: Vec<_> = patched.iter().map(|&(place, _)| place).collect();
        for (place, value) in patched {
            self.pools.at_mut(place).store(entity, value);
        }
        for place in changed {
            self.after_change(place, entity);
        }
        Ok(())
    }

    pub fn restore_engine_state_json(&mut self, entity: EntityId, components: &Json) -> Result<()> {
        self.check_alive(entity)?;
        if !components.is_object() {
            plana_core::bail!("engine state must be a JSON object");
        }
        for (place, value) in self.patched(
            Some(entity),
            components,
            FieldFilter::All,
            Self::engine_state_pool,
        )? {
            self.pools.at_mut(place).store(entity, value);
        }
        self.forget_synced_transforms();
        Ok(())
    }

    pub fn check_components_removable(&self, names: &[String]) -> Result<()> {
        for name in names {
            let Some(pool) = self.pool_by_name(name) else {
                return Err(Error::not_found(format!("unknown component type '{name}'")));
            };
            if pool.is_owned() {
                let message = format!("{name} is engine state only its module adds or removes");
                return Err(Error::refused(message));
            }
        }
        Ok(())
    }

    pub fn remove_components_by_name(&mut self, entity: EntityId, names: &[String]) -> Result<()> {
        self.check_alive(entity)?;
        self.check_components_removable(names)?;
        for name in names {
            let place = self.pools_by_name[name.as_str()];
            self.pools.at_mut(place).remove(entity);
            self.after_change(place, entity);
        }
        Ok(())
    }

    pub fn inspect(&self) -> Json {
        let mut counts = Json::object();
        for pool in self.pools.iter() {
            counts.set(pool.info().name, pool.len());
        }
        json_object! {
            "scene_name": &self.scene_name,
            "required_game_module": self.required_game_module.as_deref(),
            "random_seed": self.entities.seed,
            "local_peer": self.entities.local_peer,
            "uuid_counter": self.uuid_counter(),
            "alive_entities": self.entities.count(),
            "allocated_entity_slots": self.entities.slot_count(),
            "recycled_entity_slots": self.entities.free_count(),
            "component_counts": counts,
            "resource_count": self.resources.len(),
            "debug_draw": self.service::<DebugDraw>().map_or(Json::Null, DebugDraw::inspect),
        }
    }
}
