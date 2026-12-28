//! Numbers of the engine and the game that people tune while it runs. Systems only read them.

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
enum Start {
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
    /// The values that people set, while a replay runs with those of its time.
    live: Option<Json>,
    pub owner: TuningOwner,
    pub revision: u64,
    pub check: fn(&Json) -> Result<()>,
    write: fn(&mut World, &Json, Start) -> Result<()>,
    to_json: fn(&World, FieldFilter) -> Json,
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
            live: None,
            owner,
            revision: 1,
            check: |values| T::default().patch(values, FieldFilter::Editable),
            write: |world, values, start| {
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
            },
            to_json: |world, filter| {
                world
                    .resource::<T>()
                    .map_or(Json::Null, |value| value.to_json(filter))
            },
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
    /// The values that the game runs with. They differ from those that people set while a replay shows its own.
    pub fn tuning_in_play_to_json(&self, name: &str, filter: FieldFilter) -> Json {
        self.find_tuning(name)
            .map_or(Json::Null, |slot| (slot.to_json)(self, filter))
    }
    /// The values that people set: what is shown to edit, saved and undone.
    pub fn tuning_to_json(&self, name: &str, filter: FieldFilter) -> Json {
        let mut values = self.tuning_in_play_to_json(name, filter);
        let live = self.find_tuning(name).and_then(|slot| slot.live.as_ref());
        for (key, value) in live.into_iter().flat_map(Json::members) {
            if values.contains(key) {
                values.set(key, value.clone());
            }
        }
        values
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
        (self.tunings[place].write)(self, values, start)?;
        self.tunings[place].revision += 1;
        Ok(())
    }

    fn write_live_tuning(&mut self, name: &str, values: &Json, start: Start) -> Result<()> {
        let is_replayed = self.is_tuning_replayed(name);
        if is_replayed && start == Start::CurrentValues {
            // The change is one of the values that people set, not of those of the past.
            let live = self.tuning_to_json(name, FieldFilter::InFile);
            let in_play = self.tuning_in_play_to_json(name, FieldFilter::InFile);
            self.replace_tuning_in_play(name, &live)?;
            if let Err(error) = self.write_tuning(name, values, start) {
                self.replace_tuning_in_play(name, &in_play)?;
                return Err(error);
            }
        } else {
            self.write_tuning(name, values, start)?;
        }
        if is_replayed {
            let live = self.tuning_in_play_to_json(name, FieldFilter::InFile);
            self.set_live_tuning(name, Some(live));
        }
        Ok(())
    }

    fn set_live_tuning(&mut self, name: &str, live: Option<Json>) {
        if let Some(slot) = self.tunings.iter_mut().find(|slot| slot.name == name) {
            slot.live = live;
        }
    }

    /// From here on `patch_tuning_in_play` and `replace_tuning_in_play` change what the game runs with, but not what people
    /// set, until `go_back_to_live_tunings`.
    pub fn begin_tuning_replay(&mut self) {
        for name in self.tuning_names() {
            if !self.is_tuning_replayed(name) {
                let live = self.tuning_in_play_to_json(name, FieldFilter::InFile);
                self.set_live_tuning(name, Some(live));
            }
        }
    }

    /// Between `begin_tuning_replay` and `go_back_to_live_tunings`.
    pub fn is_tuning_replayed(&self, name: &str) -> bool {
        self.find_tuning(name)
            .is_some_and(|slot| slot.live.is_some())
    }

    /// Returns the names of the tunings that this changed.
    pub fn go_back_to_live_tunings(&mut self) -> Vec<&'static str> {
        let mut changed = Vec::new();
        for name in self.tuning_names() {
            let place = self.tunings.iter().position(|slot| slot.name == name);
            let Some(live) = place.and_then(|place| self.tunings[place].live.take()) else {
                continue;
            };
            if live == self.tuning_in_play_to_json(name, FieldFilter::InFile) {
                continue;
            }
            self.replace_tuning_in_play(name, &live)
                .expect("values that the same tuning wrote");
            changed.push(name);
        }
        changed
    }

    pub fn tuning_names(&self) -> Vec<&'static str> {
        self.tunings.iter().map(|slot| slot.name).collect()
    }

    pub fn patch_tuning(&mut self, name: &str, values: &Json) -> Result<()> {
        self.write_live_tuning(name, values, Start::CurrentValues)
    }
    /// What `values` leaves out goes back to its default, but not how the person looks at the world.
    pub fn replace_tuning(&mut self, name: &str, values: &Json) -> Result<()> {
        let values = self.with_view_options(name, values);
        self.write_live_tuning(name, &values, Start::Defaults)
    }
    /// The fields named become exactly these values, also a map: an entry that `values` lacks goes.
    pub fn restore_tuning_fields(&mut self, name: &str, values: &Json) -> Result<()> {
        if !values.is_object() {
            bail!("'{name}' tuning values must be a JSON object");
        }
        let mut next = self.tuning_to_json(name, FieldFilter::InFile);
        for (key, value) in values.members() {
            next.set(key, value.clone());
        }
        self.replace_tuning(name, &next)
    }

    pub fn patch_tuning_in_play(&mut self, name: &str, values: &Json) -> Result<()> {
        self.write_tuning(name, values, Start::CurrentValues)
    }
    pub fn replace_tuning_in_play(&mut self, name: &str, values: &Json) -> Result<()> {
        let values = self.with_view_options(name, values);
        self.write_tuning(name, &values, Start::Defaults)
    }

    fn with_view_options(&self, name: &str, values: &Json) -> Json {
        let mut next = values.clone();
        if let (Some(slot), true) = (self.find_tuning(name), next.is_object()) {
            let current = self.tuning_in_play_to_json(name, FieldFilter::Saved);
            for (key, value) in current.members() {
                if slot.is_view_option(key) && !next.contains(key) {
                    next.set(key, value.clone());
                }
            }
        }
        next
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
