//! Fast Restart: the whole game goes on in a new world, after its code changed or in a new process.

use std::collections::BTreeMap;

use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_gameplay::game::Game;
use plana_gameplay::save_game::{
    FastRestartRun, SaveScope, fast_restart_to_json, save_game_from_json,
};
use plana_platform::files::Files;
use plana_world::prefab::authoring::EditedScene;
use plana_world::scene::edits::SceneEditSet;
use plana_world::scene::load_scene;
use plana_world::tuning_file::find_unsaved_tuning_fields;

use super::particle_edits::ParticleEdits;
use super::scenes::{PlayStart, SceneFile, empty_scene};
use super::tunings::load_tuning_files;
use super::{Runtime, make_world};

fn json_of<Path: AsRef<str>>(edited: BTreeMap<Path, Json>) -> Json {
    let mut json = Json::object();
    for (path, edits) in edited {
        json.set(path.as_ref(), edits);
    }
    json
}

impl Runtime {
    fn unsaved_tuning(&self) -> Json {
        let mut unsaved = Json::object();
        for slot in self.world.tunings() {
            let mut fields = find_unsaved_tuning_fields(&self.world, slot);
            let live = self.world.tuning_to_json(slot.name, FieldFilter::Saved);
            for (field, value) in live.members() {
                if slot.is_view_option(field) {
                    fields.set(field, value.clone());
                }
            }
            if !fields.is_empty() {
                unsaved.set(slot.name, fields);
            }
        }
        unsaved
    }

    /// Everything the game needs to go on in another world or process.
    pub fn fast_restart_to_json(&self) -> Result<Json> {
        let start = self.play_start.as_ref();
        let edits_to_json = |edits: &SceneEditSet| edits.to_json();
        let run = FastRestartRun {
            tick: self.simulation.tick,
            random_seed: self.world.entities().seed(),
            paused: self.simulation.paused,
            played: start.is_some(),
            new_scene_name: match self.scene_path() {
                Some(_) => String::new(),
                None => self.world.scene_name.clone(),
            },
            scene_edits: edits_to_json(&self.scene.edits),
            play_start_scene: start
                .and_then(|start| start.scene.clone())
                .unwrap_or_default(),
            play_start_tick: start.map_or(0, |start| start.tick),
            play_start_scene_edits: start.map_or_else(
                || edits_to_json(&SceneEditSet::default()),
                |start| edits_to_json(&start.scene_edits),
            ),
            unsaved_tuning: self.unsaved_tuning(),
            unsaved_particle_effects: json_of(self.unsaved_effects()),
            unsaved_materials: json_of(self.changed_material_looks()),
        };
        fast_restart_to_json(&self.world, self.scene.path_or_empty(), &run)
    }

    pub fn write_fast_restart(&self, path: &str) -> Result<()> {
        let restart = self.fast_restart_to_json()?;
        self.files.write(path, &restart.to_canonical_text())
    }

    /// Returns what the new build could not take over.
    pub fn load_fast_restart(&mut self, path: &str) -> Result<Vec<String>> {
        let root = self.files.read_json(path).context("Fast Restart")?;
        self.restore_fast_restart(root).context(path)
    }

    fn restore_fast_restart(&mut self, root: Json) -> Result<Vec<String>> {
        let mut contents = save_game_from_json(root.clone(), &self.world, SaveScope::FastRestart)?;
        let mut dropped = std::mem::take(&mut contents.dropped);
        let run = std::mem::take(&mut contents.run);
        let mut read_edits = |edits: &Json| {
            SceneEditSet::from_json(edits).unwrap_or_else(|error| {
                dropped.push(format!("unsaved scene edits: {}", error.message));
                SceneEditSet::default()
            })
        };
        let edits = read_edits(&run.scene_edits);
        let play_start_edits = read_edits(&run.play_start_scene_edits);
        // The entities of the save already have the edits.
        let SceneFile {
            path,
            text,
            root: scene,
        } = if contents.scene.is_set() {
            self.read_scene(contents.scene.as_str())?
        } else {
            SceneFile {
                path: None,
                text: String::new(),
                root: empty_scene(&run.new_scene_name, ""),
            }
        };
        let unedited = EditedScene {
            scene,
            instance_edits: SceneEditSet::default(),
            skipped: Vec::<Uuid>::new(),
        };
        self.load_world(path, text, &unedited, Some(contents))?;
        for (name, fields) in run.unsaved_tuning.members() {
            for (field, value) in fields.members() {
                let mut patch = json_object! {};
                patch.set(field, value.clone());
                if let Err(error) = self.world.patch_tuning(name, &patch) {
                    let problem = error.message;
                    dropped.push(format!("unsaved tuning {name}.{field}: {problem}"));
                }
            }
        }
        dropped.extend(self.restore_unsaved_effects(&run.unsaved_particle_effects));
        dropped.extend(self.restore_material_looks(&run.unsaved_materials));
        self.loaded_save = Some(root);
        self.set_scene_edits(edits);
        self.simulation.tick = run.tick;
        self.set_random_seed(run.random_seed);
        self.set_paused(run.paused);
        self.play_start = run.played.then(|| PlayStart {
            scene: Some(run.play_start_scene).filter(|scene| !scene.is_empty()),
            tick: run.play_start_tick,
            scene_edits: play_start_edits,
        });
        Ok(dropped)
    }

    /// Goes on with another build of the game. Without an error returns what that build could not take over; with one
    /// the game goes on as it was.
    pub fn swap_game(&mut self, game: Option<Box<dyn Game>>) -> Result<Vec<String>> {
        let saved = self.fast_restart_to_json().context("rebuild world")?;
        let edits = self.scene.edits.clone();
        let play_start_edits = self
            .play_start
            .as_ref()
            .map(|start| start.scene_edits.clone());
        self.try_restart(game.as_deref(), saved.clone())
            .context("rebuild world")?;

        // Keyframes hold copies of the game's component pools.
        self.recorder.drop_keyframes();
        if let Some(rewind) = &mut self.rewind {
            rewind.drop_keyframes();
        }
        let seed = self.world.entities().seed();
        (self.world, self.systems) = make_world(seed, &self.files, &self.assets, game.as_deref())?;
        self.game = game;
        self.particle_edits = ParticleEdits::default();
        self.prepare_world()?;
        let dropped = self.restore_fast_restart(saved).context("rebuilt world")?;
        // The same scenes go on, so their undo steps still fit.
        self.set_scene_edits(edits);
        if let (Some(start), Some(edits)) = (&mut self.play_start, play_start_edits) {
            start.scene_edits = edits;
        }
        Ok(dropped)
    }

    /// Finds in a world of its own whether the game can go on with this build.
    fn try_restart(&self, game: Option<&dyn Game>, saved: Json) -> Result<()> {
        let (mut trial, _) = make_world(
            self.world.entities().seed(),
            &self.files,
            &self.assets,
            game,
        )?;
        load_tuning_files(&mut trial, &*self.files)?;
        let contents = save_game_from_json(saved, &trial, SaveScope::FastRestart)?;
        if contents.scene.is_set() {
            let scene = self.read_scene(contents.scene.as_str())?;
            load_scene(&mut trial, &scene.root).context("scene")?;
        }
        Ok(())
    }
}
