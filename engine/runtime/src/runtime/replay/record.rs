//! Writing down what comes into a play.

use std::rc::Rc;

use log::{error, warn};
use plana_anim::shown_pose::ShownPoses;
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Mat4;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{SaveScope, SaveSlots, save_game_to_json};
use plana_physics::physics_world::PhysicsWorld;
use plana_world::components::FreeFlyCamera;
use plana_world::scene::edits::{EntityEdits, SceneEditSet};
use plana_world::system::SystemStage;
use rayon::prelude::*;

use super::{MAX_RECORDING_SEC, Recording};
use crate::config::InputRecording;
use crate::input_log::{InputLog, OtherPlayersLog};
use crate::level_file::ParkedUnit;
use crate::recording::{
    AtTick, KeptScene, OutsideChange, PlayRecording, RecordedStart, SceneAndEdits, hash_to_text,
};
use crate::runtime::Runtime;
use crate::runtime::scenes::{PlayStart, SceneFile, empty_scene};
use crate::runtime::tunings::all_tunings_in_play;
use plana_core::hash::{Hasher64, hash_bytes64};

fn warn_about_skipped(entities: &[Uuid]) {
    if !entities.is_empty() {
        let count = entities.len();
        warn!("Input recording leaves out edits of {count} entities the scene file does not have");
    }
}

impl Runtime {
    /// Two plays with the same hash are in the same state. What only the drawing changes is not part of it.
    pub fn simulation_state_hash(&self) -> String {
        self.hash_state(None)
    }

    /// The hash, and what it was made of: each entity by its Uuid, and the game's resources.
    pub fn simulation_state(&self) -> (String, Json) {
        let mut entities = Json::object();
        let hash = self.hash_state(Some(&mut |mut json, pose_hash| {
            if let Some(pose_hash) = pose_hash {
                json.set("pose_hash", hash_to_text(pose_hash));
            }
            let uuid = json.str_or("uuid", "").to_owned();
            json.remove("uuid");
            entities.set(&uuid, json);
        }));
        let resources = self.world.game_resources_to_json(FieldFilter::All);
        let state = json_object! { "entities": entities, "resources": resources };
        (hash, state)
    }

    /// `take` gets every entity, and the hash of its pose if it has one.
    fn hash_state(&self, mut take: Option<&mut dyn FnMut(Json, Option<u64>)>) -> String {
        let mut drawn = self.systems.written_components(SystemStage::FrameUpdate);
        drawn.extend(self.systems.written_components(SystemStage::Extract));
        let to_text = |json: &mut Json| {
            let components = &mut json["components"];
            for component in &drawn {
                components.remove(component);
            }
            // It only tells a jump from a move while the game runs: a scene loaded with an edit starts it anew.
            for component in components.members_mut().values_mut() {
                component.remove("teleport_serial");
            }
            json.to_compact_text()
        };
        let mut state = Hasher64::default();
        let poses = ShownPoses::of(&self.world);
        for entity in self.world.entities().all() {
            if self.world.has::<FreeFlyCamera>(entity) {
                continue;
            }
            let mut json = self.world.entity_to_json(entity, FieldFilter::All);
            state.add(to_text(&mut json).as_bytes());
            let joints = poses.model_matrices(entity).iter();
            let joints = joints.flat_map(Mat4::to_cols_array);
            let pose: Vec<u8> = joints.flat_map(f32::to_le_bytes).collect();
            state.add(&pose);
            if let Some(take) = &mut take {
                take(json, (!pose.is_empty()).then(|| hash_bytes64(&pose)));
            }
        }
        // Most of a large level, so on every core, and only its hashes stay in memory.
        let forms = self.world.parked_files();
        let keeps_entities = take.is_some();
        let hash_unit = |unit: &&ParkedUnit| {
            let mut entities = forms.to_json(&*unit.read()?);
            let mut hash = Hasher64::default();
            for json in &mut entities {
                hash.add(to_text(json).as_bytes());
            }
            if !keeps_entities {
                entities.clear();
            }
            Some((hash.finish(), entities))
        };
        let parked: Vec<_> = self.divided_level().parked().collect();
        let parked: Vec<_> = parked.par_iter().filter_map(hash_unit).collect();
        for (hash, entities) in parked {
            state.add(&hash.to_le_bytes());
            if let Some(take) = &mut take {
                entities.into_iter().for_each(|json| take(json, None));
            }
        }
        let resources = self.world.game_resources_to_json(FieldFilter::All);
        if !resources.is_empty() {
            state.add(resources.to_compact_text().as_bytes());
        }
        hash_to_text(state.finish())
    }

    /// Called by every tick in which game time passes.
    pub(in crate::runtime) fn start_play_if_waiting(&mut self) {
        if self.replay.running().is_none() {
            self.rewind = None;
            if std::mem::take(&mut self.save_slots_are_recorded) {
                self.send_save_slots(None);
            }
        }
        if self.play_start.is_none() {
            self.play_start = Some(PlayStart {
                scene: self.scene.path.clone(),
                scene_name: self.world.scene_name.clone(),
                required_game_module: self.world.required_game_module.clone(),
                tick: self.simulation.tick,
                scene_edits: SceneEditSet::default(),
            });
        }
        if std::mem::take(&mut self.recorder.starts_with_next_tick) {
            // A replay begins without the bodies that edits before the play have left.
            if let Some(physics) = self.world.resource_mut::<PhysicsWorld>() {
                physics.reset();
            }
            if self.config.input_recording != InputRecording::Off {
                self.recorder.recording = Some(self.begin_recording());
            }
        }
    }

    fn begin_recording(&mut self) -> Recording {
        let tick_sec = self.config.tick_sec();
        let (start, start_scene) = if let Some(running) = self.replay.running() {
            (running.recorded.start.clone(), None)
        } else {
            let mut start = self.capture_recorded_start();
            // Where this fails, each keyframe tells that there is no going back to it.
            let kept = self.keep_scene(&start.scene).ok().map(|(scene, skipped)| {
                warn_about_skipped(&skipped);
                for uuid in skipped {
                    start.scene.edits.set(uuid, EntityEdits::default());
                }
                (self.scene_revision(), Rc::new(scene))
            });
            (start, kept)
        };
        let waiting = self.world.waiting_requests_to_json();
        let to_change = |request: &Json| AtTick {
            tick: 0,
            what: OutsideChange::Request {
                name: request.str_or("request", "").to_owned(),
                fields: request["fields"].clone(),
            },
        };
        let play = PlayRecording {
            start,
            ticks: InputLog::with_limit((MAX_RECORDING_SEC / tick_sec).ceil() as u64),
            other_players: OtherPlayersLog::default(),
            replayed_changes: waiting.elements().iter().map(to_change).collect(),
            unreplayable_changes: Vec::new(),
            tick_sec,
            game: self.game_name().map(str::to_owned),
            prefab_hashes: Json::object(),
            end_state_hash: None,
        };
        Recording {
            start_scene,
            ..Recording::new(play, self.scene.edits.record_count())
        }
    }

    /// The save the world was loaded from, with what was edited since. The one that was loaded would undo those edits.
    fn capture_start_save(&mut self) -> Option<Json> {
        let scope = self.loaded_save?;
        let saved = self.with_whole_level(|runtime| match scope {
            SaveScope::Game => save_game_to_json(&runtime.world, runtime.scene.path_or_empty()),
            SaveScope::FastRestart => runtime.whole_level_to_json(),
        });
        saved
            .inspect_err(|error| {
                let problem = &error.message;
                error!("Input recording starts without the loaded save: {problem}");
            })
            .ok()
    }

    fn copy_open_scene(&self) -> SceneAndEdits {
        SceneAndEdits {
            path: self.scene.path.clone(),
            name: self.world.scene_name.clone(),
            text: self.scene.text.clone(),
            edits: self.scene.edits.clone(),
        }
    }

    /// The open scene with its edits.
    pub(super) fn keep_open_scene(&self) -> Result<KeptScene> {
        let (scene, skipped) = self.keep_scene(&self.copy_open_scene())?;
        warn_about_skipped(&skipped);
        Ok(scene)
    }

    /// The scene with its edits, and the entities with edits that the scene does not have.
    pub(super) fn keep_scene(&self, scene: &SceneAndEdits) -> Result<(KeptScene, Vec<Uuid>)> {
        // The text of an effect is no scene.
        let is_scene_file = |path: &String| path.ends_with(SCENE_SUFFIX);
        if scene.path.as_ref().is_some_and(is_scene_file) && scene.edits.is_empty() {
            let unedited = KeptScene {
                text: scene.text.clone(),
                instance_edits: SceneEditSet::default(),
            };
            return Ok((unedited, Vec::new()));
        }
        let file = match &scene.path {
            None => SceneFile::without_file(empty_scene(&scene.name, None)),
            path => self.scene_file(path.clone(), scene.text.read()?.to_string())?,
        };
        let mut edited = self.put_edits(file, &scene.edits);
        let skipped = std::mem::take(&mut edited.skipped);
        Ok((edited.into(), skipped))
    }

    fn capture_recorded_start(&mut self) -> RecordedStart {
        let save = self.capture_start_save();
        let state = self.world.resource::<GameState>();
        let slots = self.world.resource::<SaveSlots>();
        let played = self.played_time();
        RecordedStart {
            tick: self.simulation.tick,
            game_sec: played.game_sec,
            scene_ticks: played.scene_ticks,
            scene: self.copy_open_scene(),
            save,
            ui_screens: self.ui.copy_open_screens(),
            tuning: all_tunings_in_play(&self.world),
            random_seed: self.world.entities().seed(),
            uuid_counter: self.scene.uuid_counter,
            local_players: self.local_players,
            person: self.local_persons.owner(),
            game_state: state.and_then(|state| state.current),
            game_pause: state.and_then(|state| state.pause),
            save_slots: slots.map(|slots| slots.slots.clone()).unwrap_or_default(),
            kept_resources: self.world.resources_kept_across_scenes_to_json(),
        }
    }

    pub(in crate::runtime) fn record_tick(&mut self, inputs: &PlayerInputs, delta_sec: f64) {
        let has_submitted = self.input.has_submitted();
        let in_multiplayer_game = self.is_in_multiplayer_game();
        let Some(recording) = &mut self.recorder.recording else {
            return;
        };
        let edit_records = self.scene.edits.record_count();
        if std::mem::replace(&mut recording.scene_edit_records, edit_records) != edit_records {
            recording.note_unreplayable("scene_edit");
        }
        if has_submitted {
            recording.note_unreplayable("player_input");
        }
        if in_multiplayer_game {
            recording.note_unreplayable("multiplayer");
        }
        if recording.play.ticks.append(&inputs.slots[0], delta_sec) {
            recording.play.other_players.append(inputs, delta_sec);
            recording.time_sec += delta_sec;
        } else {
            recording.left_out_sec += delta_sec;
        }
    }

    /// For what a replay does again before the next tick.
    pub(in crate::runtime) fn record_change(&mut self, what: OutsideChange) {
        if let Some(recording) = &mut self.recorder.recording {
            recording.play.replayed_changes.push(AtTick {
                tick: recording.play.ticks.tick_count(),
                what,
            });
        }
    }

    pub(super) fn finish_recording(&self) -> Result<PlayRecording> {
        if self.config.input_recording == InputRecording::Off {
            return Err(Error::refused("this game does not record input"));
        }
        let recording = self.recorder.recording.as_ref();
        let Some(recording) = recording.filter(|recording| !recording.play.ticks.is_empty()) else {
            return Err(Error::refused(
                "nothing recorded yet: no tick has run since the scene started",
            ));
        };
        let mut play = recording.play.clone();
        for (path, hash) in self.world.prefabs.content_hashes() {
            play.prefab_hashes.set(path, format!("{hash:016x}"));
        }
        Ok(play)
    }

    /// The play since the scene was loaded, as a `.replay.json`.
    pub fn build_replay(&self) -> Result<Json> {
        let mut play = self.finish_recording()?;
        play.end_state_hash = (!play.ticks.is_full()).then(|| self.simulation_state_hash());
        play.to_json()
    }
}
