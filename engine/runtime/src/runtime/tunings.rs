use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::names::describe_unknown_name;
use plana_world::tuning_file::{
    load_tuning_file, replace_tuning_from_file, replace_tuning_in_play_from_file, save_tuning_file,
    tuning_file_path, tuning_in_play_file_json,
};
use plana_world::world::World;
use plana_world::world::tuning::TuningSlot;

use super::Runtime;
use crate::recording::{OutsideChange, TuningChange};

/// With the values that the game runs with.
pub(super) fn all_tunings_in_play(world: &World) -> Json {
    let mut files = Json::object();
    for name in world.tuning_names() {
        files.set(name, tuning_in_play_file_json(world, name));
    }
    files
}

/// Every tuning at its defaults, then as its file says. The error names each wrong file, which keeps the defaults.
pub(super) fn load_tuning_files(world: &mut World, files: &dyn Files) -> Result<()> {
    let mut problems = Vec::new();
    for name in world.tuning_names() {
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
        self.tuning_slot(name)?;
        self.world.patch_tuning(name, values)?;
        if self.world.is_tuning_replayed(name) {
            self.record_tuning_in_play(name);
        } else {
            self.record_tuning_patch(name, values);
        }
        Ok(())
    }

    /// Takes the values of a tuning file; what it does not name goes back to the default.
    pub fn replace_tuning(&mut self, name: &str, file: &Json) -> Result<()> {
        self.tuning_slot(name)?;
        replace_tuning_from_file(&mut self.world, name, file.clone())?;
        self.record_tuning_in_play(name);
        Ok(())
    }

    /// The fields named become exactly these values; a map loses the entries that `values` lacks.
    pub fn restore_tuning_fields(&mut self, name: &str, values: &Json) -> Result<()> {
        self.tuning_slot(name)?;
        self.world.restore_tuning_fields(name, values)?;
        self.record_tuning_in_play(name);
        Ok(())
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
            let known = self.world.tuning_names();
            let problem = describe_unknown_name("tuning domain", name, &known);
            Error::new(ErrorCode::NotFound, problem)
        })
    }

    /// Does what was recorded. The values that people set stay as they are.
    pub(super) fn replay_tuning_change(&mut self, name: &str, change: &TuningChange) -> Result<()> {
        self.tuning_slot(name)?;
        match change {
            TuningChange::File(file) => {
                replace_tuning_in_play_from_file(&mut self.world, name, file.clone())?;
                self.record_tuning_in_play(name);
            }
            TuningChange::Patch(values) => {
                self.world.patch_tuning_in_play(name, values)?;
                self.record_tuning_patch(name, values);
            }
        }
        Ok(())
    }

    fn record_tuning_patch(&mut self, name: &str, values: &Json) {
        let mut played = values.clone();
        if let Some(slot) = self.world.find_tuning(name) {
            let is_played = |field: &String| !slot.is_view_option(field);
            played.members_mut().retain(|field, _| is_played(field));
        }
        let changes_only_the_view = played.is_empty() && !values.is_empty();
        if !changes_only_the_view {
            self.record_tuning_change(name, TuningChange::Patch(played));
        }
    }

    fn record_tuning_in_play(&mut self, name: &str) {
        let file = tuning_in_play_file_json(&self.world, name);
        self.record_tuning_change(name, TuningChange::File(file));
    }

    fn record_tuning_change(&mut self, name: &str, change: TuningChange) {
        self.record_change(OutsideChange::Tuning {
            name: name.to_owned(),
            change,
        });
    }

    /// Puts back the tuning as people set it, after a replay or a rewind.
    pub(super) fn go_back_to_live_tunings(&mut self) {
        for name in self.world.go_back_to_live_tunings() {
            self.record_tuning_in_play(name);
        }
    }
}
