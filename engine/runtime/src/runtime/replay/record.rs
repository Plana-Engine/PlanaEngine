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
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{SaveScope, SaveSlots, save_game_to_json};
use plana_physics::physics_world::PhysicsWorld;
use plana_world::components::FreeFlyCamera;
use plana_world::scene::edits::SceneEditSet;
use plana_world::system::SystemStage;

use super::{MAX_RECORDING_SEC, Recording};
use crate::config::InputRecording;
use crate::input_log::{InputLog, OtherPlayersLog};
use crate::recording::{AtTick, KeptScene, OutsideChange, PlayRecording, RecordedStart};
use crate::runtime::Runtime;
use crate::runtime::scenes::{PlayStart, empty_scene};
use crate::runtime::tunings::all_tunings_in_play;
use plana_core::hash::hash_bytes64;

fn hash_text(bytes: &[u8]) -> String {
    format!("fnv1a64:{:016x}", hash_bytes64(bytes))
}

impl Runtime {
    /// Two plays with the same hash are in the same state. What only the drawing changes is not part of it.
    pub fn simulation_state_hash(&self) -> String {
        self.simulation_state().0
    }

    /// The hash, and what it was made of: each entity by its Uuid, and the game's resources.
    pub fn simulation_state(&self) -> (String, Json) {
        let mut drawn = self.systems.written_components(SystemStage::FrameUpdate);
        drawn.extend(self.systems.written_components(SystemStage::Extract));
        let mut state: Vec<u8> = Vec::new();
        let mut entities = Json::object();
        let poses = ShownPoses::of(&self.world);
        let in_world = self.world.entities().all().into_iter();
        let in_world = in_world.filter(|&entity| !self.world.has::<FreeFlyCamera>(entity));
        let in_world = in_world.map(|entity| {
            let json = self.world.entity_to_json(entity, FieldFilter::All);
            (Some(entity), json)
        });
        let parked = self.list_parked_entities().into_iter();
        for (entity, mut json) in in_world.chain(parked.map(|json| (None, json))) {
            let components = &mut json["components"];
            drawn
                .iter()
                .for_each(|component| components.remove(component));
            // It only tells a jump from a move while the game runs: a scene loaded with an edit starts it anew.
            for component in components.members_mut().values_mut() {
                component.remove("teleport_serial");
            }
            state.extend(json.to_compact_text().as_bytes());
            let joints_start = state.len();
            let joints = entity.map(|entity| poses.model_matrices(entity));
            for number in joints.into_iter().flatten().flat_map(Mat4::to_cols_array) {
                state.extend(&number.to_le_bytes());
            }
            if state.len() > joints_start {
                json.set("pose_hash", hash_text(&state[joints_start..]));
            }
            let uuid = json.str_or("uuid", "").to_owned();
            json.remove("uuid");
            entities.set(&uuid, json);
        }
        let resources = self.world.game_resources_to_json(FieldFilter::All);
        if !resources.is_empty() {
            state.extend(resources.to_compact_text().as_bytes());
        }
        let json = json_object! { "entities": entities, "resources": resources };
        (hash_text(&state), json)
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
        let (start, start_scene_revision) = match self.replay.running() {
            Some(running) => (running.recorded.start.clone(), None),
            None => (self.capture_recorded_start(), Some(self.scene_revision())),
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
            end_state: None,
        };
        Recording {
            start_scene_revision,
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

    /// The open scene with its edits.
    pub(super) fn keep_open_scene(&self) -> Result<KeptScene> {
        // The text of an effect is no scene.
        let is_scene_file = self.scene.path_or_empty().ends_with(SCENE_SUFFIX);
        if is_scene_file && self.scene.edits.is_empty() {
            return Ok(KeptScene {
                text: self.scene.text.clone(),
                instance_edits: SceneEditSet::default(),
            });
        }
        let edited = self.scene_with_edits(&self.scene.edits)?;
        if !edited.skipped.is_empty() {
            warn!(
                "Input recording leaves out edits of {} entities the scene file does not have",
                edited.skipped.len()
            );
        }
        Ok(edited.into())
    }

    fn capture_recorded_start(&mut self) -> RecordedStart {
        let save = self.capture_start_save();
        let scene = self.keep_open_scene().unwrap_or_else(|error| {
            let problem = error.message;
            error!("Input recording starts from an empty scene: {problem}");
            KeptScene {
                text: empty_scene("", None).to_canonical_text().into(),
                instance_edits: SceneEditSet::default(),
            }
        });
        let state = self.world.resource::<GameState>();
        let slots = self.world.resource::<SaveSlots>();
        let played = self.played_time();
        RecordedStart {
            tick: self.simulation.tick,
            game_sec: played.game_sec,
            scene_ticks: played.scene_ticks,
            scene_path: self.scene.path.clone(),
            scene: Rc::new(scene),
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
        if !play.ticks.is_full() {
            let (hash, state) = self.simulation_state();
            play.end_state_hash = Some(hash);
            play.end_state = Some(state);
        }
        for (path, hash) in self.world.prefabs.content_hashes() {
            play.prefab_hashes.set(path, format!("{hash:016x}"));
        }
        Ok(play)
    }

    /// The play since the scene was loaded, as a `.replay.json`.
    pub fn build_replay(&self) -> Result<Json> {
        self.finish_recording()?.to_json()
    }
}
