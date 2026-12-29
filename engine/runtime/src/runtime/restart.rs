//! Fast Restart: the whole game goes on in a new world, after its code changed or in a new process.

use std::collections::BTreeMap;

use plana_core::error::{Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_gameplay::game::Game;
use plana_gameplay::player::MAX_PLAYER_SLOTS;
use plana_gameplay::save_game::{
    FastRestartRun, SaveScope, SavedPlayStart, fast_restart_to_json, save_game_from_json,
};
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
    pub fn fast_restart_to_json(&mut self) -> Result<Json> {
        self.with_whole_level(|runtime| runtime.whole_level_to_json())
    }

    fn whole_level_to_json(&self) -> Result<Json> {
        let played = self.played_time();
        let run = FastRestartRun {
            tick: self.simulation.tick,
            game_sec: played.game_sec,
            scene_ticks: played.scene_ticks,
            random_seed: self.world.entities().seed(),
            paused: self.simulation.paused,
            local_players: self.local_players,
            play_start: self.play_start.as_ref().map(|start| SavedPlayStart {
                scene: start.scene.clone(),
                scene_name: start.scene_name.clone(),
                required_game_module: start.required_game_module.clone(),
                tick: start.tick,
                scene_edits: start.scene_edits.to_json(),
            }),
            new_scene_name: match self.scene_path() {
                Some(_) => None,
                None => Some(self.world.scene_name.clone()),
            },
            scene_edits: self.scene.edits.to_json(),
            unsaved_tuning: self.unsaved_tuning(),
            unsaved_particle_effects: json_of(self.unsaved_effects()),
            unsaved_materials: json_of(self.changed_material_looks()),
            waiting_requests: self.world.waiting_requests_to_json(),
            open_screens: self.ui.copy_open_screens(),
        };
        fast_restart_to_json(&self.world, self.scene.path_or_empty(), &run)
    }

    pub fn write_fast_restart(&mut self, path: &str) -> Result<()> {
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
            let mut edits = SceneEditSet::from_json(edits).unwrap_or_else(|error| {
                dropped.push(format!("unsaved scene edits: {}", error.message));
                SceneEditSet::default()
            });
            // `contents.dropped` names them.
            edits.forget_unknown_types(&self.world);
            edits
        };
        let edits = read_edits(&run.scene_edits);
        let play_start = run.play_start.map(|start| PlayStart {
            scene: start.scene,
            scene_name: start.scene_name,
            required_game_module: start.required_game_module,
            tick: start.tick,
            scene_edits: read_edits(&start.scene_edits),
        });
        // The entities of the save already have the edits.
        let SceneFile {
            path,
            text,
            root: scene,
        } = if let Some(scene) = &contents.scene {
            self.read_scene(scene.as_str())?
        } else {
            SceneFile {
                path: None,
                text: String::new(),
                root: empty_scene(&run.new_scene_name.unwrap_or_default(), None),
            }
        };
        let unedited = EditedScene {
            scene,
            instance_edits: SceneEditSet::default(),
            skipped: Vec::<Uuid>::new(),
        };
        // The scene load joins this many players.
        let players = run.local_players.clamp(1, MAX_PLAYER_SLOTS as u32);
        let players_before = std::mem::replace(&mut self.local_players, players);
        self.load_world(path, text, &unedited, Some(contents), 0)
            .inspect_err(|_| self.local_players = players_before)?;
        self.platform.set_local_player_count(players as usize);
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
        for request in run.waiting_requests.elements() {
            let name = request.str_or("request", "");
            if let Err(error) = self.world.send_request_json(name, &request["fields"]) {
                dropped.push(format!("request {name}: {}", error.message));
            }
        }
        self.loaded_save = Some(root);
        self.set_scene_edits(edits);
        self.simulation.tick = run.tick;
        let played = self.played_time_mut();
        played.game_sec = run.game_sec;
        played.scene_ticks = run.scene_ticks;
        if let Err(error) = self.restore_screens(&run.open_screens) {
            dropped.push(format!("open UI screens: {}", error.message));
        }
        self.set_random_seed(run.random_seed);
        self.set_paused(run.paused);
        self.play_start = play_start;
        Ok(dropped)
    }

    /// Goes on with another build of the game. Without an error returns what that build could not take over; with one
    /// the game goes on as it was.
    pub fn swap_game(&mut self, game: Option<Box<dyn Game>>) -> Result<Vec<String>> {
        let saved = self.fast_restart_to_json().context("rebuild world")?;
        let mut edits = self.scene.edits.clone();
        let mut play_start_edits = self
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
        let viewer_camera = self.viewer_camera().clone();
        let seed = self.world.entities().seed();
        (self.world, self.systems) = make_world(seed, &self.files, &self.assets, game.as_deref())?;
        *self.viewer_camera_mut() = viewer_camera;
        self.game = game;
        self.particle_edits = ParticleEdits::default();
        self.prepare_world()?;
        self.ui.follow_game(&self.world);
        let dropped = self.restore_fast_restart(saved).context("rebuilt world")?;
        for edits in play_start_edits.iter_mut().chain([&mut edits]) {
            edits.forget_unknown_types(&self.world);
        }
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
        if let Some(scene) = &contents.scene {
            let scene = self.read_scene(scene.as_str())?;
            load_scene(&mut trial, &scene.root).context("scene")?;
        }
        Ok(())
    }
}
