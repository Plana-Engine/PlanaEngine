//! Recording what comes into a play, playing it again, and going back in it.
//!
//! Every few seconds of a recorded play a keyframe keeps everything the next tick reads, so a rewind restores the last
//! one before the time wanted and replays only the ticks after it. A keyframe also holds the edits made before it,
//! which a replay from the start of the scene, the way back when no keyframe fits, leaves out.

use std::rc::Rc;

use log::{info, warn};
use plana_anim::shown_pose::ShownPoses;
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Mat4;
use plana_core::reflect::{FieldFilter, Reflect};
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{
    SaveScope, SaveSlots, SaveSlotsUpdateRequest, save_game_from_json,
};
use plana_physics::physics_world::PhysicsWorld;
use plana_world::components::FreeFlyCamera;
use plana_world::prefab::authoring::{EditedScene, apply_instance_edits};
use plana_world::scene::edits::SceneEditSet;
use plana_world::scene::{apply_world_difference, load_scene_with};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Snapshot;
use plana_world::world::World;

use super::Runtime;
use super::scenes::PlayStart;
use super::tunings::all_tuning_files;
use crate::config::InputRecording;
use crate::input_log::{ActionSpan, InputLog, OtherPlayersLog};
use crate::players::LocalPersons;
use crate::recording::{
    AtTick, OutsideChange, PlayRecording, RecordedStart, unreplayable_changes_to_json,
};
use crate::sounds::{Release, release_sounds};

const MAX_RECORDING_SEC: f64 = 3600.0;
const MAX_UNREPLAYABLE_CHANGES: usize = 64;
const CATCH_UP_TICKS_PER_FRAME: u64 = 600;
/// Past this many every other one is dropped and the spacing doubles, so a long play keeps a bounded count.
const MAX_KEYFRAMES: usize = 32;
const KEYFRAME_EVERY_SEC: f64 = 2.0;

pub(super) struct Keyframe {
    /// How many ticks and changes of the recording came before it.
    recorded_ticks: u64,
    replayed_changes: usize,
    time_sec: f64,
    tick: u64,
    local_players: u32,
    world: Snapshot,
    open_screens: Vec<String>,
}

#[derive(Clone)]
struct Keyframes {
    kept: Vec<Rc<Keyframe>>,
    every_sec: f64,
}

impl Default for Keyframes {
    fn default() -> Self {
        Self {
            kept: Vec::new(),
            every_sec: KEYFRAME_EVERY_SEC,
        }
    }
}

impl Keyframes {
    fn is_due(&self, time_sec: f64) -> bool {
        let last_sec = self.kept.last().map_or(0.0, |last| last.time_sec);
        time_sec >= last_sec + self.every_sec
    }
    fn add(&mut self, keyframe: Keyframe) {
        self.kept.push(Rc::new(keyframe));
        if self.kept.len() > MAX_KEYFRAMES {
            let mut index = 0;
            self.kept.retain(|_| {
                index += 1;
                index % 2 == 0
            });
            self.every_sec *= 2.0;
        }
    }
}

struct Recording {
    play: PlayRecording,
    /// How often the scene had been edited when the last tick was recorded.
    scene_edit_records: u64,
    time_sec: f64,
    /// Played since the log was full.
    left_out_sec: f64,
    keyframes: Keyframes,
}

impl Recording {
    fn new(play: PlayRecording, scene_edit_records: u64) -> Self {
        Self {
            time_sec: play.ticks.length_sec(),
            play,
            scene_edit_records,
            left_out_sec: 0.0,
            keyframes: Keyframes::default(),
        }
    }
    fn played_sec(&self) -> f64 {
        self.time_sec + self.left_out_sec
    }
    fn note_unreplayable(&mut self, what: &str) {
        if self.play.unreplayable_changes.len() < MAX_UNREPLAYABLE_CHANGES {
            self.play.unreplayable_changes.push(AtTick {
                tick: self.play.ticks.tick_count(),
                what: what.to_owned(),
            });
        }
    }
}

pub(super) struct InputRecorder {
    /// The scene was loaded and no time has passed in it.
    starts_with_next_tick: bool,
    /// `None` before the first tick of a scene, and while the game records nothing.
    recording: Option<Recording>,
}

impl Default for InputRecorder {
    fn default() -> Self {
        Self {
            starts_with_next_tick: true,
            recording: None,
        }
    }
}

impl InputRecorder {
    pub fn start_with_next_tick(&mut self) {
        *self = Self::default();
    }
    /// A file changed that a replay does not read again.
    pub fn note_hot_reload(&mut self) {
        if let Some(recording) = &mut self.recording {
            recording.note_unreplayable("hot_reload");
        }
    }
    pub fn drop_keyframes(&mut self) {
        if let Some(recording) = &mut self.recording {
            recording.keyframes.kept.clear();
        }
    }
    fn played_sec(&self) -> f64 {
        self.recording.as_ref().map_or(0.0, Recording::played_sec)
    }
}

pub(super) struct RunningReplay {
    recorded: Rc<PlayRecording>,
    next_tick: u64,
    next_change: usize,
    /// Until then many ticks run in each frame.
    fast_until_tick: u64,
    end_tick: u64,
    /// Set for a rewind: the tuning as people had it. The replayed ticks run with the values of their time.
    live_tuning: Option<Json>,
}

impl RunningReplay {
    fn is_catching_up(&self) -> bool {
        self.next_tick < self.fast_until_tick
    }
    pub fn ticks_this_frame(&self, clock_ticks: u32) -> u32 {
        let ticks = if self.is_catching_up() {
            (self.fast_until_tick - self.next_tick).min(CATCH_UP_TICKS_PER_FRAME)
        } else {
            u64::from(clock_ticks).min(self.end_tick.saturating_sub(self.next_tick))
        };
        ticks as u32
    }
}

pub(super) struct EndedReplay {
    next_tick: u64,
    end_tick: u64,
    /// `None` when it was stopped before its end.
    result: Option<Json>,
}

#[derive(Default)]
pub(super) enum Replay {
    #[default]
    None,
    Running(RunningReplay),
    Ended(EndedReplay),
}

impl Replay {
    pub fn running(&self) -> Option<&RunningReplay> {
        match self {
            Self::Running(running) => Some(running),
            _ => None,
        }
    }
    pub fn is_catching_up(&self) -> bool {
        self.running().is_some_and(RunningReplay::is_catching_up)
    }
    fn is_rewinding(&self) -> bool {
        self.running().is_some_and(|run| run.live_tuning.is_some())
    }
    pub fn check_not_playing(&self, before: &str) -> Result<()> {
        if self.running().is_some() && !self.is_rewinding() {
            let message = format!("a replay is playing; stop it before {before}");
            return Err(Error::new(ErrorCode::Refused, message));
        }
        Ok(())
    }
    pub fn live_tuning_mut(&mut self) -> Option<&mut Json> {
        match self {
            Self::Running(running) => running.live_tuning.as_mut(),
            _ => None,
        }
    }
}

/// A play that was rewound: it can be gone through in both directions until the game goes on from some time in it.
pub(super) struct RewindTimeline {
    recorded: Rc<PlayRecording>,
    keyframes: Keyframes,
    length_sec: f64,
    scene_generation: u64,
}

impl RewindTimeline {
    pub fn drop_keyframes(&mut self) {
        self.keyframes.kept.clear();
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RewindPosition {
    pub length_sec: f64,
    pub current_sec: f64,
    pub previous_tick_sec: f64,
    pub next_tick_sec: Option<f64>,
    /// The ticks up to the time wanted still run.
    pub seeking: bool,
    /// The play is longer than what a recording holds, so it cannot be rewound to now.
    pub past_recording: bool,
    /// The recording began with a scene the game loaded, not with the play.
    pub since_scene_load: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub struct RecordedChange {
    pub time_sec: f64,
    pub label: String,
}

/// What a timeline shows of a play.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct RecordedPlay {
    pub length_sec: f64,
    pub inputs: Vec<ActionSpan>,
    pub changes: Vec<RecordedChange>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct StartedReplay {
    pub tick_count: u64,
    pub start_tick: u64,
    /// The first tick that runs at the speed of the play.
    pub watch_from_tick: u64,
    pub duration_sec: f64,
    pub warnings: Vec<String>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct StartedRewind {
    pub tick_count: u64,
    /// The end of the tick the game goes back to.
    pub time_sec: f64,
    pub length_sec: f64,
    /// `None` when the play is replayed from its start.
    pub from_keyframe_sec: Option<f64>,
    pub warnings: Vec<String>,
}

fn refused<T>(message: impl Into<String>) -> Result<T> {
    Err(Error::new(ErrorCode::Refused, message))
}

struct Fnv1a64(u64);

impl Fnv1a64 {
    fn add(&mut self, bytes: &[u8]) {
        for byte in bytes {
            self.0 = (self.0 ^ u64::from(*byte)).wrapping_mul(0x0100_0000_01B3);
        }
    }
}

// Recording

impl Runtime {
    /// Two plays with the same hash are in the same state. What only the drawing changes is not part of it.
    pub fn simulation_state_hash(&self) -> String {
        let mut drawn = self.systems.stage_writes(SystemStage::FrameUpdate);
        drawn.extend(self.systems.stage_writes(SystemStage::Extract));
        let mut hash = Fnv1a64(0xCBF2_9CE4_8422_2325);
        let poses = ShownPoses::of(&self.world);
        for entity in self.world.entities().all() {
            if self.world.has::<FreeFlyCamera>(entity) {
                continue;
            }
            let mut json = self.world.entity_to_json(entity, FieldFilter::All);
            let components = json.entry("Components");
            drawn
                .iter()
                .for_each(|component| components.erase(component));
            hash.add(json.to_compact_text().as_bytes());
            let joints = poses.model_matrices(entity).iter();
            for number in joints.flat_map(Mat4::to_cols_array) {
                hash.add(&number.to_le_bytes());
            }
        }
        let resources = self.world.game_resources_to_json(FieldFilter::All);
        if !resources.is_empty() {
            hash.add(resources.to_compact_text().as_bytes());
        }
        format!("fnv1a64:{:016x}", hash.0)
    }

    /// Called by every tick in which game time passes.
    pub(super) fn start_play_if_waiting(&mut self) {
        if self.replay.running().is_none() {
            self.rewind = None;
            if std::mem::take(&mut self.save_slots_are_recorded) {
                self.send_save_slots(None);
            }
        }
        if self.play_start.is_none() {
            self.play_start = Some(PlayStart {
                scene: self.scene.path.clone(),
                tick: self.simulation.tick,
                scene_edits: SceneEditSet::default(),
            });
        }
        if std::mem::take(&mut self.recorder.starts_with_next_tick) {
            // A replay begins without the bodies that edits before the play have left.
            if let Some(physics) = self.world.service_mut::<PhysicsWorld>() {
                physics.reset();
            }
            if self.config.input_recording != InputRecording::Off {
                self.recorder.recording = Some(self.begin_recording());
            }
        }
    }

    fn begin_recording(&self) -> Recording {
        let tick_sec = self.config.tick_sec();
        let start = match self.replay.running() {
            Some(running) => running.recorded.start.clone(),
            None => self.capture_recorded_start(),
        };
        let waiting = self.world.waiting_requests_to_json();
        let to_change = |request: &Json| AtTick {
            tick: 0,
            what: OutsideChange::Request {
                name: request.str_or("Request", "").to_owned(),
                fields: request.get("Fields").clone(),
            },
        };
        let play = PlayRecording {
            start,
            ticks: InputLog::with_limit((MAX_RECORDING_SEC / tick_sec).ceil() as u64),
            other_players: OtherPlayersLog::default(),
            replayed_changes: waiting.elements().iter().map(to_change).collect(),
            unreplayable_changes: Vec::new(),
            tick_sec,
            game: self.game_name().to_owned(),
            prefab_hashes: Json::object(),
            end_state_hash: None,
        };
        Recording::new(play, self.scene.edits.record_count())
    }

    fn capture_recorded_start(&self) -> RecordedStart {
        let edited = self
            .scene_with_edits(&self.scene.edits)
            .unwrap_or_else(|error| {
                let problem = error.message;
                log::error!("Input recording starts from an empty scene: {problem}");
                EditedScene {
                    scene: super::scenes::empty_scene("", ""),
                    instance_edits: SceneEditSet::default(),
                    skipped: Vec::new(),
                }
            });
        if !edited.skipped.is_empty() {
            warn!(
                "Input recording leaves out edits of {} entities the scene file does not have",
                edited.skipped.len()
            );
        }
        let state = self.world.resource::<GameState>();
        let slots = self.world.resource::<SaveSlots>();
        RecordedStart {
            tick: self.simulation.tick,
            scene_path: self.scene.path_or_empty().to_owned(),
            scene: edited.scene,
            instance_edits: edited.instance_edits,
            save: self.loaded_save.clone(),
            ui_screens: self.open_screens.clone(),
            tuning: all_tuning_files(&self.world),
            random_seed: self.world.entities().seed(),
            local_players: self.local_players,
            person: self.local_persons.owner(),
            game_state: state.map(|state| state.current).unwrap_or_default(),
            game_pause: state.map(|state| state.pause).unwrap_or_default(),
            save_slots: slots.map(|slots| slots.slots.clone()).unwrap_or_default(),
            kept_resources: self.world.resources_kept_across_scenes_to_json(),
        }
    }

    pub(super) fn record_tick(&mut self, inputs: &PlayerInputs, delta_sec: f64) {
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
    pub(super) fn record_change(&mut self, what: OutsideChange) {
        if let Some(recording) = &mut self.recorder.recording {
            recording.play.replayed_changes.push(AtTick {
                tick: recording.play.ticks.tick_count(),
                what,
            });
        }
    }

    fn finish_recording(&self) -> Result<PlayRecording> {
        if self.config.input_recording == InputRecording::Off {
            return refused("this game does not record input");
        }
        let recording = self.recorder.recording.as_ref();
        let Some(recording) = recording.filter(|recording| !recording.play.ticks.is_empty()) else {
            return refused("nothing recorded yet: no tick has run since the scene started");
        };
        let mut play = recording.play.clone();
        if !play.ticks.is_full() {
            play.end_state_hash = Some(self.simulation_state_hash());
        }
        for (path, hash) in self.world.prefabs.content_hashes() {
            play.prefab_hashes.set(path, format!("{hash:016x}"));
        }
        Ok(play)
    }

    /// The play since the scene was loaded, as a `.replay.json`.
    pub fn build_replay(&self) -> Result<Json> {
        Ok(self.finish_recording()?.to_json())
    }
}

// Replaying

impl Runtime {
    /// Plays a recording from its start. With `watch_last_sec` everything before those seconds runs as fast as it can.
    pub fn start_replay(
        &mut self,
        recording: &Json,
        watch_last_sec: Option<f64>,
    ) -> Result<StartedReplay> {
        if self.replay.is_rewinding() {
            return refused("a rewind is replaying its ticks; start the replay after it");
        }
        let recorded = Rc::new(PlayRecording::from_json(recording)?);
        let tick_sec = self.config.tick_sec();
        if recorded.tick_sec.to_bits() != tick_sec.to_bits() {
            let recorded_hz = if recorded.tick_sec > 0.0 {
                1.0 / recorded.tick_sec
            } else {
                0.0
            };
            bail!(
                "replay file: recorded at {recorded_hz} ticks a second, this game runs {} (FixedTickHz); replay it \
                 in a game with the same tick rate (--tick-rate in development builds)",
                self.config.tick_hz
            );
        }
        let warnings = self.restore_recorded_start(&recorded)?;
        let tick_count = recorded.ticks.tick_count();
        let watched_ticks = watch_last_sec.map_or(tick_count, |sec| {
            ((sec.max(0.0) / tick_sec).round() as u64).min(tick_count)
        });
        info!(
            "Replaying {tick_count} ticks of '{}'",
            recorded.start.scene_path
        );
        let fast_until_tick = tick_count - watched_ticks;
        self.run_replay(RunningReplay {
            recorded,
            next_tick: 0,
            next_change: 0,
            fast_until_tick,
            end_tick: tick_count,
            live_tuning: None,
        });
        let start_tick = self.simulation.tick;
        Ok(StartedReplay {
            tick_count,
            start_tick,
            watch_from_tick: start_tick + fast_until_tick,
            duration_sec: tick_count as f64 * tick_sec,
            warnings,
        })
    }

    fn run_replay(&mut self, replay: RunningReplay) {
        let is_from_start = replay.next_tick == 0;
        self.replay = Replay::Running(replay);
        self.simulation.paused = false;
        self.simulation.pending_steps = 0;
        self.save_slots_are_recorded = true;
        if is_from_start {
            // The requests that waited when the recording began are part of its start, also when no tick is replayed.
            self.repeat_due_changes(|_| true);
        }
    }

    /// Returns warnings about what may make the replay end differently.
    fn restore_recorded_start(&mut self, recorded: &PlayRecording) -> Result<Vec<String>> {
        let start = &recorded.start;
        let mut warnings = Vec::new();
        if recorded.game != self.game_name() {
            warnings.push(format!(
                "recorded with game module '{}', this engine runs '{}'",
                recorded.game,
                self.game_name()
            ));
        }
        if !recorded.unreplayable_changes.is_empty() {
            warnings.push(format!(
                "{} change(s) were made while recording (see UnreplayableChanges); the replay does not repeat them \
                 and may end differently",
                recorded.unreplayable_changes.len()
            ));
        }
        let save = match &start.save {
            None => None,
            Some(save) => {
                let scope = if save.contains("Scope") {
                    SaveScope::FastRestart
                } else {
                    SaveScope::Game
                };
                let contents = save_game_from_json(save.clone(), &self.world, scope)
                    .context("replay file: StartSave")?;
                let dropped = contents.dropped.iter();
                warnings.extend(dropped.map(|dropped| format!("StartSave: {dropped}")));
                Some(contents)
            }
        };
        let kept_resources = self
            .world
            .read_game_resources(&start.kept_resources, FieldFilter::All)
            .context("replay file: StartKeptResources")?;
        warnings.extend(find_changed_prefabs(
            &mut self.world,
            &recorded.prefab_hashes,
        ));

        // The scene load joins this many players, in the order the recorded play had them.
        let live_players = std::mem::replace(&mut self.local_players, start.local_players);
        let live_persons = std::mem::replace(
            &mut self.local_persons,
            LocalPersons::of_owner(start.person),
        );
        let edited = EditedScene {
            scene: start.scene.clone(),
            instance_edits: start.instance_edits.clone(),
            skipped: Vec::new(),
        };
        let path = Some(start.scene_path.clone()).filter(|path| !path.is_empty());
        self.load_world(path, start.scene.to_canonical_text(), &edited, save)
            .inspect_err(|_| {
                self.local_players = live_players;
                self.local_persons = live_persons;
            })
            .context("replay file: StartScene with StartInstanceEdits")?;
        release_sounds(&mut self.world, Release::AllSounds);
        self.platform
            .set_local_player_count(start.local_players as usize);
        self.loaded_save.clone_from(&start.save);
        for set in kept_resources {
            set(&mut self.world);
        }
        self.world.set_resource(SaveSlots {
            slots: start.save_slots.clone(),
        });
        for (name, file) in start.tuning.members() {
            if let Err(error) = self.replace_tuning(name, file) {
                let problem = error.message;
                warnings.push(format!("tuning '{name}' was not restored: {problem}"));
            }
        }
        self.open_screens.clone_from(&start.ui_screens);
        if let Some(state) = self.world.resource_mut::<GameState>() {
            state.go_on_in(start.game_state, start.game_pause);
        }
        if self.world.entities().seed() != start.random_seed {
            self.set_random_seed(start.random_seed);
        }
        self.simulation.tick = start.tick;
        Ok(warnings)
    }

    pub fn stop_replay(&mut self) {
        if let Replay::Running(running) = std::mem::take(&mut self.replay) {
            self.replay = Replay::Ended(EndedReplay {
                next_tick: running.next_tick,
                end_tick: running.end_tick,
                result: None,
            });
            self.restore_live_tuning(&running.live_tuning.unwrap_or_else(Json::object));
        }
    }

    pub fn is_replaying(&self) -> bool {
        self.replay.running().is_some()
    }

    /// Does again what came in from outside before the next tick, as long as `is_wanted`.
    fn repeat_due_changes(&mut self, is_wanted: fn(&OutsideChange) -> bool) {
        while let Replay::Running(running) = &mut self.replay {
            let recorded = running.recorded.clone();
            let next = recorded.replayed_changes.get(running.next_change);
            let is_due = |change: &&AtTick<OutsideChange>| change.tick <= running.next_tick;
            let Some(change) = next.filter(is_due).filter(|change| is_wanted(&change.what)) else {
                return;
            };
            running.next_change += 1;
            let (what, name, repeated) = match &change.what {
                OutsideChange::Request { name, fields } => {
                    ("request", name, self.send_recorded_request(name, fields))
                }
                OutsideChange::Tuning { name, change } => (
                    "the change of tuning",
                    name,
                    self.change_tuning(name, change.clone()),
                ),
            };
            if let Err(error) = repeated {
                let problem = error.message;
                warn!("Replay could not repeat {what} '{name}': {problem}");
            }
        }
    }

    pub(super) fn repeat_save_slot_answers(&mut self) {
        self.repeat_due_changes(|change| {
            matches!(change, OutsideChange::Request { name, .. } if name == SaveSlotsUpdateRequest::NAME)
        });
    }

    /// Puts the recorded input in place of the live one and returns how long the tick is; `None` without a replay.
    pub(super) fn replay_next_tick(&mut self, inputs: &mut PlayerInputs) -> Option<f64> {
        self.repeat_due_changes(|_| true);
        let Replay::Running(running) = &mut self.replay else {
            return None;
        };
        let tick = running.next_tick;
        running.next_tick += 1;
        let first = running
            .recorded
            .ticks
            .tick(tick)
            .cloned()
            .unwrap_or_default();
        let others = running.recorded.other_players.tick(tick);
        let all = std::iter::once(first.actions).chain(others);
        for (slot, actions) in inputs.slots.iter_mut().zip(all) {
            let known_names = slot.known_names.take();
            *slot = actions;
            slot.known_names = known_names;
        }
        Some(first.delta_sec)
    }

    pub(super) fn finish_replay_if_done(&mut self) {
        let is_done = |run: &RunningReplay| run.next_tick >= run.end_tick;
        if !self.replay.running().is_some_and(is_done) {
            return;
        }
        let Replay::Running(mut running) = std::mem::take(&mut self.replay) else {
            return;
        };
        self.simulation.paused = true;
        self.simulation.pending_steps = 0;
        let result = match running.live_tuning.take() {
            Some(live_tuning) => self.finish_rewind(&running, &live_tuning),
            None => self.compare_with_recording(&running.recorded),
        };
        self.replay = Replay::Ended(EndedReplay {
            next_tick: running.next_tick,
            end_tick: running.end_tick,
            result: Some(result),
        });
    }

    fn compare_with_recording(&self, recorded: &PlayRecording) -> Json {
        let actual = self.simulation_state_hash();
        let expected = recorded.end_state_hash.as_ref();
        let matches = expected.map(|expected| *expected == actual);
        let tick = self.simulation.tick;
        let outcome = match matches {
            None => "not compared",
            Some(true) => "matches the recording",
            Some(false) => "differs from the recording",
        };
        info!("Replay finished at tick {tick}: state {outcome}");
        json_object! {
            "EndTick": tick,
            "ExpectedStateHash": expected.cloned().unwrap_or_default(),
            "ActualStateHash": actual,
            "Matches": matches.map_or(Json::Null, Json::from),
        }
    }

    pub fn inspect_replay(&self) -> Json {
        let (phase, tick, tick_count, result) = match &self.replay {
            Replay::None => ("idle", 0, 0, None),
            Replay::Running(run) if run.live_tuning.is_some() => {
                ("rewinding", run.next_tick, run.end_tick, None)
            }
            Replay::Running(run) => ("playing", run.next_tick, run.end_tick, None),
            Replay::Ended(ended) => {
                let phase = if ended.result.is_some() {
                    "finished"
                } else {
                    "stopped"
                };
                (
                    phase,
                    ended.next_tick,
                    ended.end_tick,
                    ended.result.as_ref(),
                )
            }
        };
        let play = self
            .recorder
            .recording
            .as_ref()
            .map(|recording| &recording.play);
        let recorded_ticks = play.map_or(0, |play| play.ticks.tick_count());
        let recording = json_object! {
            "StartTick": play.map_or(self.simulation.tick, |play| play.start.tick),
            "TickCount": recorded_ticks,
            "DurationSec": recorded_ticks as f64 * self.config.tick_sec(),
            "Full": play.is_some_and(|play| play.ticks.is_full()),
            "UnreplayableChanges":
                unreplayable_changes_to_json(play.map_or(&[], |play| &play.unreplayable_changes)),
        };
        json_object! {
            "Phase": phase,
            "Tick": tick,
            "TickCount": tick_count,
            "Result": result.cloned().unwrap_or_else(Json::object),
            "Recording": recording,
        }
    }
}

fn find_changed_prefabs(world: &mut World, recorded_hashes: &Json) -> Vec<String> {
    let changed = |(path, recorded): (&String, &Json)| match world
        .load_prefab(&PrefabPath::from_text(path.as_str()))
    {
        Err(error) => Some(format!(
            "prefab '{path}' cannot be read now: {}",
            error.message
        )),
        Ok(prefab) if recorded.as_str() != Some(&format!("{:016x}", prefab.content_hash)) => {
            Some(format!(
                "prefab '{path}' changed since the recording; the replay spawns the current file and may end \
                 differently"
            ))
        }
        Ok(_) => None,
    };
    recorded_hashes
        .members()
        .iter()
        .filter_map(changed)
        .collect()
}

// Rewinding

impl Runtime {
    pub(super) fn capture_keyframe_if_due(&mut self) {
        if self.config.input_recording != InputRecording::InputAndKeyframes
            || self.replay.is_rewinding()
        {
            return;
        }
        let Some(recording) = &mut self.recorder.recording else {
            return;
        };
        let time_sec = recording.time_sec;
        if !recording.keyframes.is_due(time_sec) {
            return;
        }
        match self.world.capture_snapshot() {
            Ok(world) => recording.keyframes.add(Keyframe {
                recorded_ticks: recording.play.ticks.tick_count(),
                replayed_changes: recording.play.replayed_changes.len(),
                time_sec,
                tick: self.simulation.tick,
                local_players: self.local_players,
                world,
                open_screens: self.open_screens.clone(),
            }),
            Err(error) => warn!(
                "No point to rewind to at {time_sec:.1} s: {}",
                error.message
            ),
        }
    }

    fn restore_keyframe(&mut self, saved: &Keyframe) -> Result<()> {
        self.world.restore_snapshot(&saved.world)?;
        release_sounds(&mut self.world, Release::AllSounds);
        self.drop_drawn_particles();
        self.open_screens.clone_from(&saved.open_screens);
        self.input.forget_waiting();
        self.pace.restart(&self.config);
        self.simulation.tick = saved.tick;
        self.set_local_players(saved.local_players);
        // The keyframe was taken before the FrameUpdate stage of its tick ran.
        let time = self.world.resource::<FixedTime>();
        let tick_sec = time.map_or(0.0, |time| f64::from(time.delta_sec));
        self.run_undrawn_frame_update(tick_sec)
    }

    /// The timeline of the play so far, or the one that was rewound before if no time has passed since.
    fn rewind_timeline(&self) -> Option<&RewindTimeline> {
        let generation = self.scene.generation;
        self.rewind
            .as_ref()
            .filter(|rewind| rewind.scene_generation == generation)
    }

    /// Goes back, or forth again, to a time of the play. The game is paused there once the ticks up to it ran.
    pub fn rewind_to(&mut self, time_sec: f64) -> Result<StartedRewind> {
        self.replay.check_not_playing("a rewind")?;
        if self.is_in_multiplayer_game() {
            return refused("other machines play along; leave the multiplayer game to rewind");
        }
        if self.rewind_timeline().is_none() {
            self.rewind = Some(self.make_rewind_timeline()?);
        }
        let rewind = self
            .rewind
            .as_ref()
            .expect("the timeline that was just made");
        let recorded = rewind.recorded.clone();
        let length_sec = rewind.length_sec;
        let wanted_sec = time_sec.clamp(0.0, length_sec);
        let recorded_sec = recorded.ticks.length_sec();
        if recorded.ticks.is_full() && wanted_sec > recorded_sec {
            return refused(format!(
                "only the first {recorded_sec:.0} s of this play were recorded; rewind to a time in them"
            ));
        }
        let end_tick = recorded.ticks.count_ticks_until(wanted_sec);
        let live_tuning = match self.replay.live_tuning_mut() {
            Some(live) => live.clone(),
            None => all_tuning_files(&self.world),
        };

        let mut warnings = Vec::new();
        let keyframe = self.restore_keyframe_before(end_tick);
        if keyframe.is_none() {
            let edits = self.scene.edits.clone();
            let text = self.scene.text.clone();
            let restored = self.restore_recorded_start(&recorded);
            self.scene.edits = edits;
            self.scene.text = text;
            match restored {
                Ok(problems) => warnings = problems,
                Err(error) => {
                    self.rewind = None;
                    self.restore_live_tuning(&live_tuning);
                    return Err(error);
                }
            }
            if let Some(rewind) = &mut self.rewind {
                rewind.scene_generation = self.scene.generation;
            }
        }
        let next_tick = keyframe.as_ref().map_or(0, |from| from.recorded_ticks);
        self.run_replay(RunningReplay {
            next_tick,
            next_change: keyframe.as_ref().map_or(0, |from| from.replayed_changes),
            fast_until_tick: end_tick,
            end_tick,
            live_tuning: Some(live_tuning),
            recorded: recorded.clone(),
        });
        Ok(StartedRewind {
            tick_count: end_tick - next_tick,
            time_sec: recorded.ticks.time_sec(end_tick),
            length_sec,
            from_keyframe_sec: keyframe.map(|from| from.time_sec),
            warnings,
        })
    }

    fn make_rewind_timeline(&self) -> Result<RewindTimeline> {
        let length_sec = self.recorder.played_sec();
        let (Some(recording), true) = (&self.recorder.recording, length_sec > 0.0) else {
            return refused("nothing to rewind: no game time has passed since the scene started");
        };
        Ok(RewindTimeline {
            recorded: Rc::new(self.finish_recording()?),
            keyframes: recording.keyframes.clone(),
            length_sec,
            scene_generation: self.scene.generation,
        })
    }

    /// Restores the last keyframe before the tick, and the recording as it was then.
    fn restore_keyframe_before(&mut self, end_tick: u64) -> Option<Rc<Keyframe>> {
        let rewind = self.rewind.as_ref()?;
        let is_before = |keyframe: &Rc<Keyframe>| keyframe.recorded_ticks <= end_tick;
        let count = rewind.keyframes.kept.partition_point(is_before);
        let mut keyframes = rewind.keyframes.clone();
        keyframes.kept.truncate(count);
        let from = keyframes.kept.last()?.clone();
        let mut play = PlayRecording::clone(&rewind.recorded);
        if let Err(error) = self.restore_keyframe(&from) {
            let problem = error.message;
            warn!("Rewind replays from the scene start: a keyframe did not restore: {problem}");
            return None;
        }
        play.ticks.keep_first(from.recorded_ticks);
        play.other_players.keep_first(from.recorded_ticks);
        play.replayed_changes.truncate(from.replayed_changes);
        play.unreplayable_changes
            .retain(|change| change.tick < from.recorded_ticks);
        self.recorder = InputRecorder {
            starts_with_next_tick: false,
            recording: Some(Recording {
                time_sec: from.time_sec,
                keyframes,
                ..Recording::new(play, self.scene.edits.record_count())
            }),
        };
        Some(from)
    }

    fn finish_rewind(&mut self, running: &RunningReplay, live_tuning: &Json) -> Json {
        if let (Some(rewind), Some(recording)) = (&self.rewind, &mut self.recorder.recording) {
            let mut keyframes = rewind.keyframes.clone();
            keyframes
                .kept
                .retain(|keyframe| keyframe.recorded_ticks <= running.end_tick);
            recording.keyframes = keyframes;
        }
        self.restore_live_tuning(live_tuning);
        if let Err(error) = self.put_later_edits_into_world(&running.recorded.start) {
            let problem = error.message;
            warn!("The rewound world lacks the edits made since the play began: {problem}");
        }
        let time_sec = running.recorded.ticks.time_sec(running.end_tick);
        info!("Rewound to {time_sec:.2} s of game time");
        json_object! { "EndTick": self.simulation.tick }
    }

    /// A rewind goes back to a world without the edits made since the recording began, but the scene keeps them.
    fn put_later_edits_into_world(&mut self, start: &RecordedStart) -> Result<()> {
        let now = self.scene_with_edits(&self.scene.edits)?;
        if now.scene == start.scene
            && now.instance_edits.to_json() == start.instance_edits.to_json()
        {
            return Ok(());
        }
        // Replaying from the start does not make these edits.
        if let Some(recording) = &mut self.recorder.recording {
            recording.note_unreplayable("scene_edit");
        }
        let before = self.make_scratch_world(&start.scene, &start.instance_edits)?;
        let after = self.make_scratch_world(&now.scene, &now.instance_edits)?;
        apply_world_difference(&mut self.world, &before, &after)?;
        self.world.sync_transforms();
        Ok(())
    }

    pub(super) fn make_scratch_world(
        &self,
        scene: &Json,
        instance_edits: &SceneEditSet,
    ) -> Result<World> {
        let mut world = World::new(self.world.entities().seed());
        self.world.register_components_in(&mut world);
        world.prefabs = self.world.prefabs.clone();
        load_scene_with(&mut world, scene, &|world| {
            apply_instance_edits(world, instance_edits)
        })?;
        Ok(world)
    }

    pub fn rewind_position(&self) -> RewindPosition {
        let played_sec = self.recorder.played_sec();
        let recording = self
            .recorder
            .recording
            .as_ref()
            .map(|recording| &recording.play);
        let timeline = self.rewind_timeline();
        let seeking = self
            .replay
            .running()
            .filter(|run| run.live_tuning.is_some());
        let current_sec =
            seeking.map_or(played_sec, |run| run.recorded.ticks.time_sec(run.end_tick));
        let play = timeline.map(|timeline| &*timeline.recorded).or(recording);
        let ticks = play.map(|play| &play.ticks);
        let play_start = self.play_start.as_ref();
        RewindPosition {
            length_sec: timeline.map_or(played_sec, |timeline| timeline.length_sec.max(played_sec)),
            current_sec,
            previous_tick_sec: ticks.map_or(0.0, |ticks| ticks.previous_tick_sec(current_sec)),
            next_tick_sec: ticks.and_then(|ticks| ticks.next_tick_sec(current_sec)),
            seeking: seeking.is_some(),
            past_recording: ticks
                .is_some_and(|ticks| ticks.is_full() && current_sec > ticks.length_sec()),
            since_scene_load: recording
                .zip(play_start)
                .is_some_and(|(play, start)| play.start.tick > start.tick),
        }
    }

    pub fn recorded_play(&self) -> RecordedPlay {
        let timeline = self.rewind_timeline().map(|timeline| &*timeline.recorded);
        let recording = self.recorder.recording.as_ref();
        let Some(play) = timeline.or(recording.map(|recording| &recording.play)) else {
            return RecordedPlay::default();
        };
        let replayed = play.replayed_changes.iter().map(|change| {
            let label = match &change.what {
                OutsideChange::Request { name, .. } => format!("request {name}"),
                OutsideChange::Tuning { name, .. } => format!("tuning {name}"),
            };
            (change.tick, label)
        });
        let unreplayable = play.unreplayable_changes.iter();
        let unreplayable =
            unreplayable.map(|change| (change.tick, format!("{} (not replayed)", change.what)));
        let mut changes: Vec<_> = replayed
            .chain(unreplayable)
            .map(|(tick, label)| RecordedChange {
                time_sec: play.ticks.time_sec(tick),
                label,
            })
            .collect();
        changes.sort_by(|a, b| a.time_sec.total_cmp(&b.time_sec));
        RecordedPlay {
            length_sec: play.ticks.length_sec(),
            inputs: play.ticks.list_action_spans(),
            changes,
        }
    }
}
