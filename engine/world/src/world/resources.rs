//! What the world holds once: data of the engine and the game, and engine services.

use std::any::{Any, TypeId};

use super::World;
use super::sharing::{PeerValue, unpack_checked};
use crate::pool::Open;
use plana_core::bail;
use plana_core::bits::BitWriter;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, Reflect, TypeInfo};
pub use plana_derive::Resource;

/// Data that a tick may change; a snapshot of the world holds a copy of it. `#[derive(Resource)]` writes it: a resource
/// that anyone may write, or with `#[resource(...)]`:
/// `key = K`: of the engine, only the module that holds a `K` writes it.
/// `on_scene_load = Reset` or `Keep`: a `GameResource`, which also derives `Reflect`.
/// `tuning = "debug_draw"`: a `Tuning`, which also derives `Reflect`.
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not a resource",
    note = "a ViewModel is only for screens: read the components and resources that it is made from"
)]
pub trait Resource: Clone + 'static {
    const RESOURCE_NAME: &'static str;
    type Key;
}

/// Handles, files that were read and scratch memory. No snapshot holds any of it, so what a later tick reads and
/// cannot make again is a `Resource` or a component instead.
pub trait Service: 'static {
    const SERVICE_NAME: &'static str;
    type Key;
    /// The world is that of another time now: drops what was made from it.
    fn after_restore(&mut self) {}
}

/// Nobody holds it: a resource with this key can only be read.
pub enum NoOne {}

/// What a game resource does when the game loads a scene. Stop, a new start of the game and a scene opened by a tool
/// reset both kinds, and loading a save brings back the saved values.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OnSceneLoad {
    /// Starts from its defaults again.
    Reset,
    /// Leaves its values: a best score, the character picked in the menu.
    Keep,
}

/// A resource of the game, which saves hold.
#[diagnostic::on_unimplemented(
    message = "`{Self}` does not say what becomes of it when a scene loads",
    note = "derive `Reflect` and `Resource`, and write `#[resource(on_scene_load = Reset)]` to start over with every scene, or `Keep`"
)]
pub trait GameResource: Resource<Key = Open> + Reflect {
    const ON_SCENE_LOAD: OnSceneLoad;
}

pub(crate) trait AnyResource: Any {
    fn is_service(&self) -> bool;
    /// `None` for a service.
    fn copy(&self) -> Option<Box<dyn AnyResource>>;
    fn after_restore(&mut self);
}

pub(crate) struct Data<T>(pub T);
pub(crate) struct Engine<T>(pub T);

impl<T: Resource> AnyResource for Data<T> {
    fn is_service(&self) -> bool {
        false
    }
    fn copy(&self) -> Option<Box<dyn AnyResource>> {
        Some(Box::new(Self(self.0.clone())))
    }
    fn after_restore(&mut self) {}
}
impl<T: Service> AnyResource for Engine<T> {
    fn is_service(&self) -> bool {
        true
    }
    fn copy(&self) -> Option<Box<dyn AnyResource>> {
        None
    }
    fn after_restore(&mut self) {
        self.0.after_restore();
    }
}

pub type ResourceSetter = Box<dyn FnOnce(&mut World)>;

pub(crate) struct GameResourceSlot {
    pub info: &'static TypeInfo,
    pub on_scene_load: OnSceneLoad,
    pub to_json: fn(&World, FieldFilter) -> Json,
    pub reset: fn(&mut World),
    copy: fn(&World) -> ResourceSetter,
    read: fn(&Json, FieldFilter) -> Result<ResourceSetter>,
    read_field: fn(&World, usize) -> Json,
    count_elements: fn(&World, usize) -> usize,
    read_element: fn(&World, usize, usize) -> Json,
    pub pack_field: fn(&World, usize, &mut BitWriter),
    pub edit_from_peer: fn(&mut World, &[PeerValue]) -> Option<()>,
}

/// One field of a game resource, for who knows it by name only.
#[derive(Clone, Copy)]
pub struct GameField<'w> {
    world: &'w World,
    slot: &'w GameResourceSlot,
    index: usize,
}

impl GameField<'_> {
    pub fn info(&self) -> &'static FieldInfo {
        &self.slot.info.fields[self.index]
    }
    pub fn read(&self) -> Json {
        (self.slot.read_field)(self.world, self.index)
    }
    /// Of an array.
    pub fn element_count(&self) -> usize {
        (self.slot.count_elements)(self.world, self.index)
    }
    pub fn read_element(&self, element: usize) -> Json {
        (self.slot.read_element)(self.world, self.index, element)
    }
}

impl World {
    pub fn set_resource<T: Resource>(&mut self, value: T) {
        self.resources
            .insert(TypeId::of::<Data<T>>(), Box::new(Data(value)));
    }
    pub fn resource<T: Resource>(&self) -> Option<&T> {
        let found: &dyn Any = self.resources.get(TypeId::of::<Data<T>>())?;
        found.downcast_ref::<Data<T>>().map(|data| &data.0)
    }
    pub fn resource_mut<T: Resource>(&mut self) -> Option<&mut T> {
        let found: &mut dyn Any = self.resources.get_mut(TypeId::of::<Data<T>>())?;
        found.downcast_mut::<Data<T>>().map(|data| &mut data.0)
    }
    pub fn remove_resource<T: Resource>(&mut self) {
        self.resources.remove(TypeId::of::<Data<T>>());
    }
    pub fn set_service<T: Service>(&mut self, service: T) {
        self.resources
            .insert(TypeId::of::<Engine<T>>(), Box::new(Engine(service)));
    }
    pub fn service<T: Service>(&self) -> Option<&T> {
        let found: &dyn Any = self.resources.get(TypeId::of::<Engine<T>>())?;
        found.downcast_ref::<Engine<T>>().map(|engine| &engine.0)
    }
    pub fn service_mut<T: Service>(&mut self) -> Option<&mut T> {
        let found: &mut dyn Any = self.resources.get_mut(TypeId::of::<Engine<T>>())?;
        found
            .downcast_mut::<Engine<T>>()
            .map(|engine| &mut engine.0)
    }

    pub fn register_game_resource<T: GameResource>(&mut self) {
        let known = self.resource::<T>().is_some();
        self.set_resource(T::default());
        if known {
            return;
        }
        assert!(
            self.game_resources
                .iter()
                .all(|slot| slot.info.name != T::NAME),
            "game resource name '{}' is registered under two types: rename one",
            T::NAME
        );
        self.game_resources.push(GameResourceSlot {
            info: T::info(),
            on_scene_load: T::ON_SCENE_LOAD,
            to_json: |world, filter| {
                world
                    .resource::<T>()
                    .map_or(Json::Null, |value| value.to_json(filter))
            },
            reset: |world| world.set_resource(T::default()),
            copy: |world| {
                let value = world.resource::<T>().cloned().unwrap_or_default();
                Box::new(|world| world.set_resource(value))
            },
            read: |fields, filter| {
                let mut value = T::default();
                value.patch(fields, filter)?;
                Ok(Box::new(|world| world.set_resource(value)))
            },
            read_field: |world, index| {
                world.resource::<T>().map_or(Json::Null, |value| {
                    value.read_field(index, FieldFilter::All)
                })
            },
            count_elements: |world, index| {
                world
                    .resource::<T>()
                    .map_or(0, |value| value.count_elements(index))
            },
            read_element: |world, index, element| {
                world.resource::<T>().map_or(Json::Null, |value| {
                    value.read_element(index, element, FieldFilter::All)
                })
            },
            pack_field: |world, index, writer| {
                if let Some(value) = world.resource::<T>() {
                    value.pack_field(index, writer);
                }
            },
            edit_from_peer: |world, sent| {
                let stored = world.resource_mut::<T>()?;
                *stored = unpack_checked(stored.clone(), sent)?;
                Some(())
            },
        });
    }

    pub(super) fn find_game_resource(&self, name: &str) -> Option<&GameResourceSlot> {
        self.game_resources
            .iter()
            .find(|slot| slot.info.name == name)
    }

    pub fn find_game_field(&self, resource: &str, field: &str) -> Option<GameField<'_>> {
        let slot = self.find_game_resource(resource)?;
        let index = slot.info.fields.iter().position(|info| info.key == field)?;
        Some(GameField {
            world: self,
            slot,
            index,
        })
    }

    pub fn game_resources_to_json(&self, filter: FieldFilter) -> Json {
        let mut all = Json::object();
        for slot in &self.game_resources {
            let kept = (slot.to_json)(self, filter);
            // A resource with no field to keep, such as one that only a screen shows, is left out.
            if !kept.is_empty() {
                all.set(slot.info.name, kept);
            }
        }
        all
    }

    pub fn copy_resources_kept_across_scenes(&self) -> Vec<ResourceSetter> {
        self.game_resources
            .iter()
            .filter(|slot| slot.on_scene_load == OnSceneLoad::Keep)
            .map(|slot| (slot.copy)(self))
            .collect()
    }
    pub fn resources_kept_across_scenes_to_json(&self) -> Json {
        let mut all = Json::object();
        for slot in self
            .game_resources
            .iter()
            .filter(|slot| slot.on_scene_load == OnSceneLoad::Keep)
        {
            all.set(slot.info.name, (slot.to_json)(self, FieldFilter::All));
        }
        all
    }

    pub fn game_resource_type(&self, name: &str) -> Option<&'static TypeInfo> {
        self.game_resources
            .iter()
            .map(|slot| slot.info)
            .find(|info| info.name == name)
    }

    /// Checks all of the values now; the setters write them.
    pub fn read_game_resources(
        &self,
        values: &Json,
        filter: FieldFilter,
    ) -> Result<Vec<ResourceSetter>> {
        if !values.is_object() {
            bail!("game resources: expected an object keyed by resource name");
        }
        let read = |(name, fields): (&String, &Json)| {
            let Some(slot) = self.find_game_resource(name) else {
                bail!("game resources: '{name}' is not a game resource this game registers");
            };
            (slot.read)(fields, filter)
                .map_err(|error| error.context(format!("game resource '{name}'")))
        };
        values.members().iter().map(read).collect()
    }
}
