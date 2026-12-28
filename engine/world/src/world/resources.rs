//! What the world holds once: data of the engine and the game, and engine services.

use std::any::Any;
use std::rc::Rc;

use super::World;
use super::sharing::{PeerValue, unpack_checked};
use super::table::ItemId;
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
pub trait Resource: Clone + 'static {
    const RESOURCE_NAME: &'static str;
    type Key;
}

/// An object that systems use and that is not world data, such as the physics engine. What a tick changes in it must be
/// in `Saved`, or a rewind leaves it out; `()` says that nothing of it changes the result of a later tick.
pub trait Service: 'static {
    const SERVICE_NAME: &'static str;
    type Key;
    type Saved: 'static;
    fn capture(&self) -> Result<Self::Saved>;
    fn restore(&mut self, saved: &Self::Saved) -> Result<()>;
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
pub trait GameResource: Resource<Key = Open> + Reflect {
    const ON_SCENE_LOAD: OnSceneLoad;
}

pub(crate) trait AnyResource: Any {
    fn is_service(&self) -> bool;
    fn capture(&self) -> Result<Kept>;
    fn restore(&mut self, kept: &Kept) -> Result<()>;
}
/// What a snapshot has of a resource.
pub(crate) enum Kept {
    Data(Box<dyn AnyResource>),
    Service(Box<dyn Any>),
}

pub(crate) struct Data<T>(pub T);
pub(crate) struct Engine<T>(pub T);

impl<T: Resource> AnyResource for Data<T> {
    fn is_service(&self) -> bool {
        false
    }
    fn capture(&self) -> Result<Kept> {
        Ok(Kept::Data(Box::new(Self(self.0.clone()))))
    }
    fn restore(&mut self, kept: &Kept) -> Result<()> {
        if let Kept::Data(data) = kept {
            let data: &dyn Any = &**data;
            self.0.clone_from(
                &data
                    .downcast_ref::<Self>()
                    .expect("a copy of the same resource")
                    .0,
            );
        }
        Ok(())
    }
}
impl<T: Service> AnyResource for Engine<T> {
    fn is_service(&self) -> bool {
        true
    }
    fn capture(&self) -> Result<Kept> {
        Ok(Kept::Service(Box::new(self.0.capture()?)))
    }
    fn restore(&mut self, kept: &Kept) -> Result<()> {
        match kept {
            Kept::Service(saved) => self
                .0
                .restore(saved.downcast_ref().expect("the state of the same service")),
            Kept::Data(_) => Ok(()),
        }
    }
}

pub type ResourceSetter = Box<dyn FnOnce(&mut World)>;

pub(crate) struct GameResourceSlot {
    pub info: &'static TypeInfo,
    pub on_scene_load: OnSceneLoad,
    pub to_json: Box<dyn Fn(&World, FieldFilter) -> Json>,
    pub reset: Rc<dyn Fn(&mut World)>,
    pub copy: Box<dyn Fn(&World) -> ResourceSetter>,
    pub read: Box<dyn Fn(&Json, FieldFilter) -> Result<ResourceSetter>>,
    pub read_field: Box<dyn Fn(&World, usize) -> Json>,
    pub write_field: Rc<dyn Fn(&mut World, usize, &Json) -> Result<()>>,
    pub count_elements: Box<dyn Fn(&World, usize) -> usize>,
    pub read_element: Box<dyn Fn(&World, usize, usize) -> Json>,
    pub pack_field: Box<dyn Fn(&World, usize, &mut BitWriter)>,
    pub edit_from_peer: Rc<dyn Fn(&mut World, &[PeerValue]) -> Option<()>>,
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
            .insert(ItemId::of::<Data<T>>(), Box::new(Data(value)));
    }
    pub fn resource<T: Resource>(&self) -> Option<&T> {
        let found: &dyn Any = self.resources.get(ItemId::of::<Data<T>>())?;
        found.downcast_ref::<Data<T>>().map(|data| &data.0)
    }
    pub fn resource_mut<T: Resource>(&mut self) -> Option<&mut T> {
        let found: &mut dyn Any = self.resources.get_mut(ItemId::of::<Data<T>>())?;
        found.downcast_mut::<Data<T>>().map(|data| &mut data.0)
    }
    pub fn remove_resource<T: Resource>(&mut self) {
        self.resources.remove(ItemId::of::<Data<T>>());
    }
    pub fn set_service<T: Service>(&mut self, service: T) {
        self.resources
            .insert(ItemId::of::<Engine<T>>(), Box::new(Engine(service)));
    }
    pub fn service<T: Service>(&self) -> Option<&T> {
        let found: &dyn Any = self.resources.get(ItemId::of::<Engine<T>>())?;
        found.downcast_ref::<Engine<T>>().map(|engine| &engine.0)
    }
    pub fn service_mut<T: Service>(&mut self) -> Option<&mut T> {
        let found: &mut dyn Any = self.resources.get_mut(ItemId::of::<Engine<T>>())?;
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
            to_json: Box::new(|world, filter| {
                world
                    .resource::<T>()
                    .map_or(Json::Null, |value| value.to_json(filter))
            }),
            reset: Rc::new(|world| world.set_resource(T::default())),
            copy: Box::new(|world| {
                let value = world.resource::<T>().cloned().unwrap_or_default();
                Box::new(|world| world.set_resource(value))
            }),
            read: Box::new(|fields, filter| {
                let mut value = T::default();
                value.patch(fields, filter)?;
                Ok(Box::new(|world| world.set_resource(value)))
            }),
            read_field: Box::new(|world, index| {
                world.resource::<T>().map_or(Json::Null, |value| {
                    value.read_field(index, FieldFilter::All)
                })
            }),
            write_field: Rc::new(|world, index, value| {
                T::info().fields[index].check(value)?;
                world.resource_mut::<T>().map_or(Ok(()), |stored| {
                    stored.write_field(index, value, FieldFilter::All)
                })
            }),
            count_elements: Box::new(|world, index| {
                world
                    .resource::<T>()
                    .map_or(0, |value| value.count_elements(index))
            }),
            read_element: Box::new(|world, index, element| {
                world.resource::<T>().map_or(Json::Null, |value| {
                    value.read_element(index, element, FieldFilter::All)
                })
            }),
            pack_field: Box::new(|world, index, writer| {
                if let Some(value) = world.resource::<T>() {
                    value.pack_field(index, writer);
                }
            }),
            edit_from_peer: Rc::new(|world, sent| {
                let stored = world.resource_mut::<T>()?;
                *stored = unpack_checked(stored.clone(), sent)?;
                Some(())
            }),
        });
    }

    pub(crate) fn find_game_resource(&self, name: &str) -> Option<&GameResourceSlot> {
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
