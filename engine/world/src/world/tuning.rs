//! Numbers of the engine and the game that people tune while it runs. Systems only read them.

use std::rc::Rc;

use super::resources::NoOne;
use super::{Resource, World};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect, TypeInfo};

pub trait Tuning: Resource<Key = NoOne> + Reflect {}

/// Whose content folder holds the tuning's file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TuningOwner {
    Engine,
    Game,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Start {
    CurrentValues,
    Defaults,
}

pub struct TuningSlot {
    pub name: &'static str,
    pub info: &'static TypeInfo,
    pub defaults: Json,
    /// What the tuning's file holds, as last read or written; the defaults without a file.
    pub saved: Json,
    /// Why the file could not be read; a save would write over what someone can still repair.
    pub file_error: Option<String>,
    pub owner: TuningOwner,
    pub revision: u64,
    pub check: Box<dyn Fn(&Json) -> Result<()>>,
    pub(crate) write: Rc<dyn Fn(&mut World, &Json, Start) -> Result<()>>,
    pub(crate) to_json: Box<dyn Fn(&World, FieldFilter) -> Json>,
    pub(crate) read_field: Box<dyn Fn(&World, usize) -> Json>,
}

impl TuningSlot {
    pub fn is_view_option(&self, key: &str) -> bool {
        self.info
            .find_field(key)
            .is_some_and(|field| field.flags.view_option)
    }
}

impl World {
    pub fn register_tuning<T: Tuning>(&mut self, owner: TuningOwner) {
        if self.resource::<T>().is_some() {
            return;
        }
        let name = T::RESOURCE_NAME;
        assert!(
            self.find_tuning(name).is_none(),
            "tuning name '{name}' is registered under two types: rename one"
        );
        let defaults = T::default();
        self.tunings.push(TuningSlot {
            name,
            info: T::info(),
            defaults: defaults.to_json(FieldFilter::Saved),
            saved: defaults.to_json(FieldFilter::InFile),
            file_error: None,
            owner,
            revision: 1,
            check: Box::new(|values| T::default().patch(values, FieldFilter::Editable)),
            write: Rc::new(|world, values, start| {
                let current = world
                    .resource_mut::<T>()
                    .expect("a tuning that is registered");
                if start == Start::CurrentValues {
                    return current.patch(values, FieldFilter::Editable);
                }
                let mut fresh = T::default();
                fresh.patch(values, FieldFilter::Editable)?;
                *current = fresh;
                Ok(())
            }),
            to_json: Box::new(|world, filter| {
                world
                    .resource::<T>()
                    .map_or(Json::Null, |value| value.to_json(filter))
            }),
            read_field: Box::new(|world, index| {
                world.resource::<T>().map_or(Json::Null, |value| {
                    value.read_field(index, FieldFilter::All)
                })
            }),
        });
        self.set_resource(defaults);
    }

    pub fn tunings(&self) -> &[TuningSlot] {
        &self.tunings
    }
    pub fn find_tuning(&self, name: &str) -> Option<&TuningSlot> {
        self.tunings.iter().find(|slot| slot.name == name)
    }
    pub fn tuning<T: Tuning>(&self) -> &T {
        self.resource()
            .unwrap_or_else(|| panic!("the tuning '{}' is not registered", T::RESOURCE_NAME))
    }
    pub fn tuning_to_json(&self, name: &str, filter: FieldFilter) -> Json {
        self.find_tuning(name)
            .map_or(Json::Null, |slot| (slot.to_json)(self, filter))
    }
    /// Goes on with every write, so that who reads the tuning knows when to apply it again.
    pub fn tuning_revision<T: Tuning>(&self) -> u64 {
        self.find_tuning(T::RESOURCE_NAME)
            .map_or(0, |slot| slot.revision)
    }

    fn write_tuning(&mut self, name: &str, values: &Json, start: Start) -> Result<()> {
        let Some(place) = self.tunings.iter().position(|slot| slot.name == name) else {
            return Err(Error::new(
                ErrorCode::NotFound,
                format!("unknown tuning '{name}'"),
            ));
        };
        if !values.is_object() {
            bail!("'{name}' tuning values must be a JSON object");
        }
        let write = self.tunings[place].write.clone();
        write(self, values, start)?;
        self.tunings[place].revision += 1;
        Ok(())
    }

    pub fn patch_tuning(&mut self, name: &str, values: &Json) -> Result<()> {
        self.write_tuning(name, values, Start::CurrentValues)
    }

    /// What `values` leaves out goes back to its default, but not how the person looks at the world.
    pub fn replace_tuning(&mut self, name: &str, values: &Json) -> Result<()> {
        let mut next = values.clone();
        if let (Some(slot), true) = (self.find_tuning(name), next.is_object()) {
            let live = self.tuning_to_json(name, FieldFilter::Saved);
            for (key, value) in live.members() {
                if slot.is_view_option(key) && !next.contains(key) {
                    next.set(key, value.clone());
                }
            }
        }
        self.write_tuning(name, &next, Start::Defaults)
    }

    pub fn mark_tuning_saved(&mut self, name: &str) {
        let saved = self.tuning_to_json(name, FieldFilter::InFile);
        if let Some(slot) = self.tunings.iter_mut().find(|slot| slot.name == name) {
            slot.saved = saved;
            slot.file_error = None;
        }
    }
    pub fn note_tuning_file_error(&mut self, name: &str, error: String) {
        if let Some(slot) = self.tunings.iter_mut().find(|slot| slot.name == name) {
            slot.file_error = Some(error);
        }
    }
}
