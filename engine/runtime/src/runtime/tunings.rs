use log::warn;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::names::describe_unknown_name;
use plana_world::tuning_file::{
    load_tuning_file, replace_tuning_from_file, save_tuning_file, tuning_file_json,
    tuning_file_path,
};
use plana_world::world::World;
use plana_world::world::tuning::TuningSlot;

use super::Runtime;
use crate::recording::{OutsideChange, TuningChange};

fn tuning_names(world: &World) -> Vec<&'static str> {
    world.tunings().iter().map(|slot| slot.name).collect()
}

pub(super) fn all_tuning_files(world: &World) -> Json {
    let mut files = Json::object();
    for name in tuning_names(world) {
        files.set(name, tuning_file_json(world, name));
    }
    files
}

/// Every tuning at its defaults, then as its file says. The error names each wrong file, which keeps the defaults.
pub(super) fn load_tuning_files(world: &mut World, files: &dyn Files) -> Result<()> {
    let mut problems = Vec::new();
    for name in tuning_names(world) {
        world.replace_tuning(name, &Json::object())?;
        let path = world.find_tuning(name).map(tuning_file_path);
        let Some(path) = path.filter(|path| files.exists(path)) else {
            continue;
        };
        if let Err(error) = load_tuning_file(world, name, files, &path) {
            problems.push(format!("{path}: {}", error.message));
        }
    }
    if problems.is_empty() {
        Ok(())
    } else {
        Err(Error::invalid(problems.join("\n")))
    }
}

impl Runtime {
    /// Changes the fields named and records it, so that a replay changes them too.
    pub fn patch_tuning(&mut self, name: &str, values: &Json) -> Result<()> {
        self.change_live_tuning(name, TuningChange::Patch(values.clone()))
    }

    /// Takes the values of a tuning file; what it does not name goes back to the default.
    pub fn replace_tuning(&mut self, name: &str, file: &Json) -> Result<()> {
        self.change_live_tuning(name, TuningChange::File(file.clone()))
    }

    /// Returns the file it wrote.
    pub fn save_tuning(&mut self, name: &str) -> Result<String> {
        let path = tuning_file_path(self.tuning_slot(name)?);
        save_tuning_file(&mut self.world, name, &*self.files, &path)?;
        // Our own write is no change from outside.
        self.content.watch(&self.files, &path);
        Ok(path)
    }

    fn tuning_slot(&self, name: &str) -> Result<&TuningSlot> {
        self.world.find_tuning(name).ok_or_else(|| {
            let known = tuning_names(&self.world);
            let problem = describe_unknown_name("tuning domain", name, &known);
            Error::new(ErrorCode::NotFound, problem)
        })
    }

    /// The tuning as people set it, also while a replay runs with the values of its time.
    pub(super) fn live_tuning(&mut self) -> Json {
        match self.replay.live_tuning_mut() {
            Some(live) => live.clone(),
            None => all_tuning_files(&self.world),
        }
    }

    /// A change made while the world has the tuning of a replay starts from the live values, not from those of the past.
    fn change_live_tuning(&mut self, name: &str, change: TuningChange) -> Result<()> {
        let live = self.replay.live_tuning_mut();
        let live_file = live.and_then(|live| live.get(name).cloned());
        if let Some(file) = live_file {
            self.change_tuning(name, TuningChange::File(file))?;
        }
        self.change_tuning(name, change)?;
        let changed = tuning_file_json(&self.world, name);
        if let Some(live) = self.replay.live_tuning_mut() {
            live.set(name, changed);
        }
        Ok(())
    }

    pub(super) fn change_tuning(&mut self, name: &str, change: TuningChange) -> Result<()> {
        self.tuning_slot(name)?;
        let replayed = match change {
            TuningChange::File(file) => {
                replace_tuning_from_file(&mut self.world, name, file.clone())?;
                TuningChange::File(file)
            }
            TuningChange::Patch(mut values) => {
                self.world.patch_tuning(name, &values)?;
                let slot = self.tuning_slot(name)?;
                let had_values = !values.is_empty();
                values
                    .members_mut()
                    .retain(|field, _| !slot.is_view_option(field));
                let changes_only_the_view = had_values && values.is_empty();
                if changes_only_the_view {
                    return Ok(());
                }
                TuningChange::Patch(values)
            }
        };
        self.record_change(OutsideChange::Tuning {
            name: name.to_owned(),
            change: replayed,
        });
        Ok(())
    }

    /// Puts back the tuning as people had set it before a replay or a rewind.
    pub(super) fn restore_live_tuning(&mut self, live: &Json) {
        for (name, file) in live.members() {
            if tuning_file_json(&self.world, name) == *file {
                continue;
            }
            if let Err(error) = self.replace_tuning(name, file) {
                let message = error.message;
                warn!("Tuning '{name}' keeps its replayed values: {message}");
            }
        }
    }
}
