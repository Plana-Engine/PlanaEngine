//! Components, resources, tunings and messages that a script defines while the program runs, and the world as a script
//! sees it: every type by its name, every field by its place in the type.

use std::any::Any;
use std::rc::Rc;

use plana_core::bits::BitWriter;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldValue, TypeInfo};

use crate::entity::{EntityId, EntityRef};
use crate::pool::{AnyPool, Members, Open};
use crate::system::Access;
use crate::world::events::AnyQueue;
use crate::world::params::SystemFn;
use crate::world::resources::{AnyResource, GameResourceSlot, Kept, ResourceSetter};
use crate::world::table::ItemId;
use crate::world::tuning::Start;
use crate::world::{OnSceneLoad, PeerValue, TuningOwner, TuningSlot, World};

pub struct ScriptField {
    pub info: FieldInfo,
    default: Json,
    /// The value as the field holds it, or why the field cannot.
    read: fn(&Json) -> Result<Json>,
}

/// A script has one kind of number; 3.0 is written as 3.
fn with_whole_numbers(value: Json) -> Json {
    const LARGEST_EXACT: f64 = 9_007_199_254_740_992.0;
    match value {
        Json::Number(number) if number.fract() == 0.0 && number.abs() < LARGEST_EXACT => {
            Json::from(number as i64)
        }
        other => other,
    }
}

impl ScriptField {
    pub fn new<T: FieldValue>(key: &'static str, default: &Json) -> Result<Self> {
        let read = |value: &Json| {
            let held = T::from_json(value, FieldFilter::All)?;
            Ok(with_whole_numbers(held.to_json(FieldFilter::All)))
        };
        Ok(Self {
            info: FieldInfo::of::<T>(key),
            default: read(default)?,
            read,
        })
    }
}

/// A type of a script. It is never freed, as the types of Rust are not: a reload makes new ones.
pub struct ScriptType {
    pub info: TypeInfo,
    defaults: Vec<Json>,
    readers: Vec<fn(&Json) -> Result<Json>>,
}

impl ScriptType {
    pub fn new(
        name: &'static str,
        description: &'static str,
        fields: Vec<ScriptField>,
    ) -> &'static Self {
        let defaults = fields.iter().map(|field| field.default.clone()).collect();
        let readers = fields.iter().map(|field| field.read).collect();
        let fields = fields.into_iter().map(|field| field.info).collect();
        Box::leak(Box::new(Self {
            info: TypeInfo::new(name, description, fields).finish(),
            defaults,
            readers,
        }))
    }
}

/// A value of a `ScriptType`.
#[derive(Clone)]
struct Row {
    of: &'static ScriptType,
    values: Vec<Json>,
}

impl Row {
    fn new(of: &'static ScriptType) -> Self {
        Self {
            of,
            values: of.defaults.clone(),
        }
    }
    fn to_json(&self, filter: FieldFilter) -> Json {
        let mut object = Json::object();
        for (field, value) in self.of.info.fields.iter().zip(&self.values) {
            if field.passes(filter) {
                object.set(field.key, value.clone());
            }
        }
        object
    }
    fn write(&mut self, index: usize, value: &Json) -> Result<()> {
        let field = &self.of.info.fields[index];
        let read = field
            .check(value)
            .and_then(|()| (self.of.readers[index])(value));
        self.values[index] =
            read.map_err(|error| error.context(format!("{}.{}", self.of.info.name, field.key)))?;
        Ok(())
    }
    /// All of the fields that `patch` names, or none.
    fn patch(&mut self, patch: &Json, filter: FieldFilter) -> Result<()> {
        self.of.info.check_named_fields(patch, filter)?;
        let mut edited = self.clone();
        for (index, field) in self.of.info.fields.iter().enumerate() {
            if let Some(value) = patch.get(field.key) {
                edited.write(index, value)?;
            }
        }
        *self = edited;
        Ok(())
    }
    fn patched(of: &'static ScriptType, patch: &Json, filter: FieldFilter) -> Result<Self> {
        let mut row = Self::new(of);
        row.patch(patch, filter)?;
        Ok(row)
    }
}

struct RowPool {
    of: &'static ScriptType,
    members: Members,
    /// Of each block, by entity.
    rows: Vec<Vec<Row>>,
}

impl RowPool {
    fn get(&self, entity: EntityId) -> Option<&Row> {
        let (block, place) = self.members.find(entity)?;
        Some(&self.rows[block][place])
    }
    fn insert(&mut self, entity: EntityId, row: Row) {
        if let Some((block, place)) = self.members.find(entity) {
            self.rows[block][place] = row;
            return;
        }
        let (block, place) = self.members.add(entity);
        if block >= self.rows.len() {
            self.rows.resize_with(block + 1, Vec::new);
        }
        self.rows[block].insert(place, row);
    }
}

impl AnyPool for RowPool {
    fn info(&self) -> &'static TypeInfo {
        &self.of.info
    }
    fn is_owned(&self) -> bool {
        false
    }
    fn members(&self) -> &Members {
        &self.members
    }
    fn membership_revision(&self) -> u64 {
        self.members.revision
    }
    fn add_default_if_missing(&mut self, entity: EntityId) {
        if !self.contains(entity) {
            self.insert(entity, Row::new(self.of));
        }
    }
    fn read_json(&self, entity: EntityId, filter: FieldFilter) -> Option<Json> {
        self.get(entity).map(|row| row.to_json(filter))
    }
    fn default_json(&self) -> Json {
        Row::new(self.of).to_json(FieldFilter::Saved)
    }
    fn read_field(&self, entity: EntityId, index: usize) -> Option<Json> {
        Some(self.get(entity)?.values[index].clone())
    }
    fn write_field(&mut self, entity: EntityId, index: usize, value: &Json) -> Result<bool> {
        let Some((block, place)) = self.members.find(entity) else {
            return Ok(false);
        };
        self.rows[block][place].write(index, value)?;
        Ok(true)
    }
    fn patched(
        &self,
        entity: Option<EntityId>,
        patch: &Json,
        filter: FieldFilter,
    ) -> Result<Box<dyn Any>> {
        let held = entity.and_then(|entity| self.get(entity));
        let mut row = held.cloned().unwrap_or_else(|| Row::new(self.of));
        row.patch(patch, filter)?;
        Ok(Box::new(row))
    }
    fn store(&mut self, entity: EntityId, value: Box<dyn Any>) {
        let row = value.downcast::<Row>().expect("a row of this pool's type");
        self.insert(entity, *row);
    }
    fn clone_empty(&self) -> Box<dyn AnyPool> {
        Box::new(Self {
            of: self.of,
            members: Members::default(),
            rows: Vec::new(),
        })
    }
    fn clone_full(&self) -> Box<dyn AnyPool> {
        Box::new(Self {
            of: self.of,
            members: self.members.clone(),
            rows: self.rows.clone(),
        })
    }
    fn restore_from(&mut self, saved: &dyn AnyPool) {
        let saved = (saved as &dyn Any)
            .downcast_ref::<Self>()
            .expect("a copy of the same component's pool");
        let revision = self.members.revision;
        self.members = saved.members.clone();
        self.members.revision = revision + 1;
        self.rows.clone_from(&saved.rows);
    }
    fn remove(&mut self, entity: EntityId) {
        if let Some((block, place)) = self.members.remove(entity) {
            self.rows[block].remove(place);
        }
    }
    fn clear(&mut self) {
        self.members.clear();
        self.rows.clear();
    }
    // Scripts do not say yet what other machines see.
    fn can_share(&self) -> bool {
        false
    }
    fn shares(&self, _: EntityId) -> bool {
        false
    }
    fn pack_field(&self, _: EntityId, _: usize, _: &mut BitWriter) {}
    fn with_peer_values(&self, _: EntityId, _: &[PeerValue]) -> Option<Box<dyn Any>> {
        None
    }
}

struct RowMessages {
    of: &'static ScriptType,
    rows: Vec<Row>,
}

impl AnyQueue for RowMessages {
    fn info(&self) -> &'static TypeInfo {
        &self.of.info
    }
    fn is_message(&self) -> bool {
        true
    }
    fn clear(&mut self) {
        self.rows.clear();
    }
    fn push_json(&mut self, fields: &Json) -> Result<()> {
        self.rows
            .push(Row::patched(self.of, fields, FieldFilter::All)?);
        Ok(())
    }
    fn to_json(&self) -> Vec<Json> {
        let to_json = |row: &Row| row.to_json(FieldFilter::Saved);
        self.rows.iter().map(to_json).collect()
    }
    fn clone_box(&self) -> Box<dyn AnyQueue> {
        Box::new(Self {
            of: self.of,
            rows: self.rows.clone(),
        })
    }
    fn end_tick(&mut self) -> usize {
        0
    }
}

/// A game resource or a tuning.
struct RowResource(Row);
impl AnyResource for RowResource {
    fn is_service(&self) -> bool {
        false
    }
    fn capture(&self) -> Result<Kept> {
        Ok(Kept::Data(Box::new(Self(self.0.clone()))))
    }
    fn restore(&mut self, kept: &Kept) -> Result<()> {
        if let Kept::Data(data) = kept {
            let data: &dyn Any = &**data;
            let saved = data.downcast_ref::<Self>();
            self.0
                .clone_from(&saved.expect("a copy of the same resource").0);
        }
        Ok(())
    }
}

/// A system of a script: what it uses is known only while the program runs.
pub struct ScriptSystem<Run> {
    pub access: Access,
    pub run: Run,
}
pub enum ByScript {}
impl<Run: Fn(&mut World) + 'static> SystemFn<Open, ByScript> for ScriptSystem<Run> {
    fn declare(&self, access: &mut Access) {
        *access = self.access.clone();
    }
    fn run(&self, world: &mut World) {
        (self.run)(world);
    }
}

/// What a script defines, to add to a world. The names were checked against it before.
impl World {
    pub fn register_script_component(&mut self, of: &'static ScriptType) {
        let pool = RowPool {
            of,
            members: Members::default(),
            rows: Vec::new(),
        };
        self.add_pool(ItemId::Script(of.info.name), Box::new(pool));
    }

    pub fn register_script_message(&mut self, of: &'static ScriptType) {
        let queue = RowMessages {
            of,
            rows: Vec::new(),
        };
        self.events
            .insert(ItemId::Script(of.info.name), Box::new(queue));
    }

    fn set_row(&mut self, id: ItemId, row: Row) {
        self.resources.insert(id, Box::new(RowResource(row)));
    }
    fn row(&self, id: ItemId) -> Option<&Row> {
        let found: &dyn Any = self.resources.get(id)?;
        found.downcast_ref::<RowResource>().map(|held| &held.0)
    }
    fn row_mut(&mut self, id: ItemId) -> Option<&mut Row> {
        let found: &mut dyn Any = self.resources.get_mut(id)?;
        found.downcast_mut::<RowResource>().map(|held| &mut held.0)
    }

    pub fn register_script_resource(
        &mut self,
        of: &'static ScriptType,
        on_scene_load: OnSceneLoad,
    ) {
        let id = ItemId::Script(of.info.name);
        self.set_row(id, Row::new(of));
        self.game_resources.push(GameResourceSlot {
            info: &of.info,
            on_scene_load,
            to_json: Box::new(move |world, filter| {
                world.row(id).map_or(Json::Null, |row| row.to_json(filter))
            }),
            reset: Rc::new(move |world| world.set_row(id, Row::new(of))),
            copy: Box::new(move |world| {
                let row = world.row(id).cloned().unwrap_or_else(|| Row::new(of));
                Box::new(move |world: &mut World| world.set_row(id, row)) as ResourceSetter
            }),
            read: Box::new(move |fields, filter| {
                let row = Row::patched(of, fields, filter)?;
                Ok(Box::new(move |world: &mut World| world.set_row(id, row)) as ResourceSetter)
            }),
            read_field: Box::new(move |world, index| {
                world
                    .row(id)
                    .map_or(Json::Null, |row| row.values[index].clone())
            }),
            write_field: Rc::new(move |world, index, value| {
                world
                    .row_mut(id)
                    .map_or(Ok(()), |row| row.write(index, value))
            }),
            count_elements: Box::new(move |world, index| {
                world
                    .row(id)
                    .map_or(0, |row| row.values[index].elements().len())
            }),
            read_element: Box::new(move |world, index, element| {
                let row = world.row(id);
                let element = row.and_then(|row| row.values[index].elements().get(element));
                element.cloned().unwrap_or_default()
            }),
            pack_field: Box::new(|_, _, _| {}),
            edit_from_peer: Rc::new(|_, _| None),
        });
    }

    /// Its file is `tuning/<name>.json` of the game.
    pub fn register_script_tuning(&mut self, of: &'static ScriptType) {
        let id = ItemId::Script(of.info.name);
        let defaults = Row::new(of);
        self.tunings.push(TuningSlot {
            name: of.info.name,
            info: &of.info,
            defaults: defaults.to_json(FieldFilter::Saved),
            saved: defaults.to_json(FieldFilter::InFile),
            file_error: None,
            owner: TuningOwner::Game,
            revision: 1,
            check: Box::new(move |values| {
                Row::patched(of, values, FieldFilter::Editable).map(|_| ())
            }),
            write: Rc::new(move |world, values, start| {
                let current = world.row_mut(id).expect("a tuning that is registered");
                if start == Start::CurrentValues {
                    return current.patch(values, FieldFilter::Editable);
                }
                *current = Row::patched(of, values, FieldFilter::Editable)?;
                Ok(())
            }),
            to_json: Box::new(move |world, filter| {
                world.row(id).map_or(Json::Null, |row| row.to_json(filter))
            }),
            read_field: Box::new(move |world, index| {
                world
                    .row(id)
                    .map_or(Json::Null, |row| row.values[index].clone())
            }),
        });
        self.set_row(id, defaults);
    }
}

/// A component type of this world, found by name once instead of for each entity.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ComponentPlace(usize);

fn unknown(what: &str, name: &str) -> Error {
    Error::new(ErrorCode::NotFound, format!("unknown {what} '{name}'"))
}

/// The world by names. Who calls it keeps to what the system declared.
impl World {
    pub fn find_component(&self, name: &str) -> Result<ComponentPlace> {
        let place = self.place_of_pool(name);
        place
            .map(ComponentPlace)
            .ok_or_else(|| unknown("component", name))
    }

    /// The entities that have all of the components, by index.
    pub fn entities_with(&self, components: &[ComponentPlace]) -> Vec<EntityId> {
        let pools = components.iter().map(|place| self.pool_at(place.0));
        let Some(rarest) = pools.min_by_key(|pool| pool.len()) else {
            return self.entities().all();
        };
        let has_all = |&entity: &EntityId| {
            let mut pools = components.iter().map(|place| self.pool_at(place.0));
            pools.all(|pool| pool.contains(entity))
        };
        rarest.members().iter().filter(has_all).collect()
    }

    pub fn has_component(&self, entity: EntityId, component: ComponentPlace) -> bool {
        self.pool_at(component.0).contains(entity)
    }
    pub fn read_component_field(
        &self,
        entity: EntityId,
        component: ComponentPlace,
        field: usize,
    ) -> Option<Json> {
        self.pool_at(component.0).read_field(entity, field)
    }
    /// `false` when the entity has no such component.
    pub fn write_component_field(
        &mut self,
        entity: EntityId,
        component: ComponentPlace,
        field: usize,
        value: &Json,
    ) -> Result<bool> {
        self.pool_at_mut(component.0)
            .write_field(entity, field, value)
    }

    /// Of a game resource or a tuning.
    pub fn read_resource_field(&self, name: &str, field: usize) -> Result<Json> {
        if let Some(slot) = self.find_game_resource(name) {
            return Ok((slot.read_field)(self, field));
        }
        let slot = self.find_tuning(name);
        slot.map(|slot| (slot.read_field)(self, field))
            .ok_or_else(|| unknown("resource", name))
    }
    pub fn write_resource_field(&mut self, name: &str, field: usize, value: &Json) -> Result<()> {
        let slot = self.find_game_resource(name);
        let write = slot.map(|slot| slot.write_field.clone());
        write.ok_or_else(|| unknown("resource", name))?(self, field, value)
    }

    pub fn write_message_json(&mut self, name: &str, fields: &Json) -> Result<()> {
        let mut queues = self.events.iter_mut();
        let queue = queues.find(|queue| queue.is_message() && queue.info().name == name);
        queue
            .ok_or_else(|| unknown("message", name))?
            .push_json(fields)
    }

    /// Adds the component once the commands apply, or changes the fields that `fields` names.
    pub fn queue_component(
        &self,
        entity: EntityRef,
        component: &'static str,
        fields: Json,
    ) -> Result<()> {
        let mut components = Json::object();
        components.set(component, fields.clone());
        self.check_components_json(None, &components, FieldFilter::All)?;
        self.commands().insert_fields(entity, component, fields);
        Ok(())
    }
    pub fn queue_component_removal(&self, entity: EntityRef, component: &'static str) {
        self.commands().remove_named(entity, component);
    }
}
