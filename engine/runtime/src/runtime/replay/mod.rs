//! Recording what comes into a play, playing it again, and going back in it.
//!
//! Every few seconds of a recorded play a keyframe keeps everything the next tick reads, so a rewind restores the last
//! one before the time wanted and replays only the ticks after it. A keyframe also holds the edits made before it,
//! which a replay from the start of the scene, the way back when no keyframe fits, leaves out.

mod differences;
mod record;
mod rewind;

use std::rc::Rc;

use log::{info, warn};
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect};
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::save_game::{
    SaveScope, SaveSlots, SaveSlotsUpdateRequest, save_game_from_json,
};
use plana_world::prefab::PrefabLibrary;
use plana_world::world::World;
use plana_world::world::{CopiedAhead, Snapshot};

pub use differences::{StateDifference, find_state_differences};

use super::Runtime;
use crate::input_log::ActionSpan;
use crate::players::LocalPersons;
use crate::recording::{
    AtTick, KeptScene, OutsideChange, PlayRecording, SceneText, TuningChange,
    unreplayable_changes_to_json,
};
use crate::runtime::scenes::SceneFile;
use crate::sounds::{Release, release_sounds};

const MAX_RECORDING_SEC: f64 = 3600.0;
const MAX_UNREPLAYABLE_CHANGES: usize = 64;
const CATCH_UP_TICKS_PER_FRAME: u64 = 600;
const KEYFRAME_EVERY_SEC: f64 = 2.0;
/// Most of a large level changes rarely. Copied in parts over so many ticks before a keyframe, it does not make one
/// frame late.
const TICKS_COPIED_AHEAD: usize = 16;
/// People go back to what they just saw. Each keyframe costs tens of MB in a large level, and an earlier time replays
/// from the scene start.
const KEYFRAMES_LAST_SEC: f64 = 30.0;

pub(super) struct Keyframe {
    /// How many ticks and changes of the recording came before it.
    recorded_ticks: u64,
    replayed_changes: usize,
    time_sec: f64,
    tick: u64,
    local_players: u32,
    world: Snapshot,
    open_screens: Vec<String>,
    /// The scene with the edits that the world has.
    scene: Rc<KeptScene>,
    /// How many edits and writes of its file made that scene.
    scene_revision: (u64, u64),
    /// The prefabs that the instances in the world were made from.
    prefabs: PrefabLibrary,
    /// Then no particle that was alive is left. A rewind to an earlier time would lack those, as only the GPU had them.
    particles_gone_at_sec: f64,
}

#[derive(Clone, Default)]
struct Keyframes {
    kept: Vec<Rc<Keyframe>>,
    /// No longer kept. They go one a tick, as freeing many at once would make a frame late.
    dropped: Vec<Rc<Keyframe>>,
}

impl Keyframes {
    fn due_sec(&self) -> f64 {
        self.kept.last().map_or(0.0, |last| last.time_sec) + KEYFRAME_EVERY_SEC
    }
    fn add(&mut self, keyframe: Keyframe) {
        self.kept.push(Rc::new(keyframe));
        let old = count_old(&self.kept, |keyframe| keyframe.time_sec);
        self.dropped.extend(self.kept.drain(..old));
    }
}

fn count_old<T>(kept: &[T], time_sec: impl Fn(&T) -> f64) -> usize {
    let oldest_sec = kept.last().map_or(0.0, &time_sec) - KEYFRAMES_LAST_SEC;
    kept.partition_point(|keyframe| time_sec(keyframe) < oldest_sec)
}

struct Recording {
    play: PlayRecording,
    /// The scene that the play began in, and its revision; `None` when the start is of another play.
    start_scene: Option<((u64, u64), Rc<KeptScene>)>,
    /// How often the scene had been edited when the last tick was recorded.
    scene_edit_records: u64,
    time_sec: f64,
    /// Played since the log was full.
    left_out_sec: f64,
    keyframes: Keyframes,
    /// For the next keyframe.
    copied_ahead: Vec<CopiedAhead>,
}

impl Recording {
    fn new(play: PlayRecording, scene_edit_records: u64) -> Self {
        Self {
            time_sec: play.ticks.length_sec(),
            play,
            start_scene: None,
            scene_edit_records,
            left_out_sec: 0.0,
            keyframes: Keyframes::default(),
            copied_ahead: Vec::new(),
        }
    }
    /// The scene as it was at that revision, if the play still holds it.
    fn find_scene(&self, revision: (u64, u64)) -> Option<&Rc<KeptScene>> {
        match self.keyframes.kept.last() {
            Some(last) if last.scene_revision == revision => Some(&last.scene),
            _ => {
                let start = self.start_scene.as_ref();
                start.and_then(|(of, scene)| (*of == revision).then_some(scene))
            }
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
    /// The scene with the edits that the world had where a rewind starts to replay; `None` when a recording is watched.
    rewind: Option<Rc<KeptScene>>,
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
        self.running().is_some_and(|run| run.rewind.is_some())
    }
    pub fn check_not_playing(&self, before: &str) -> Result<()> {
        if self.running().is_some() && !self.is_rewinding() {
            let message = format!("a replay is playing; stop it before {before}");
            return Err(Error::refused(message));
        }
        Ok(())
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

impl Runtime {
    /// Plays a recording from its start. With `watch_last_sec` everything before those seconds runs as fast as it can.
    pub fn start_replay(
        &mut self,
        recording: &Json,
        watch_last_sec: Option<f64>,
    ) -> Result<StartedReplay> {
        if self.replay.is_rewinding() {
            return Err(Error::refused(
                "a rewind is replaying its ticks; start the replay after it",
            ));
        }
        if self.is_in_multiplayer_game() {
            return Err(Error::refused(
                "other machines play along; leave the multiplayer game to watch a replay",
            ));
        }
        let recorded = Rc::new(PlayRecording::from_json(recording, |path| {
            self.read_text_to_replay(path)
        })?);
        let tick_sec = self.config.tick_sec();
        if recorded.tick_sec.to_bits() != tick_sec.to_bits() {
            let recorded_hz = if recorded.tick_sec > 0.0 {
                1.0 / recorded.tick_sec
            } else {
                0.0
            };
            bail!(
                "replay file: recorded at {recorded_hz} ticks a second, this game runs {} (fixed_tick_hz); replay it \
                 in a game with the same tick rate (--tick-rate in development builds)",
                self.config.tick_hz
            );
        }
        let (warnings, _) = self.restore_recorded_start(&recorded)?;
        // The world has the edits in it, but the file of the scene does not.
        let scene = &recorded.start.scene;
        self.scene.text = scene.text.clone();
        self.set_scene_edits(scene.edits.clone());
        let tick_count = recorded.ticks.tick_count();
        let watched_ticks = watch_last_sec.map_or(tick_count, |sec| {
            ((sec.max(0.0) / tick_sec).round() as u64).min(tick_count)
        });
        info!(
            "Replaying {tick_count} ticks of '{}'",
            recorded.start.scene.path.as_deref().unwrap_or_default()
        );
        let fast_until_tick = tick_count - watched_ticks;
        self.run_replay(RunningReplay {
            recorded,
            next_tick: 0,
            next_change: 0,
            fast_until_tick,
            end_tick: tick_count,
            rewind: None,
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
        self.put_settings_of_file();
        if is_from_start {
            // The requests that waited when the recording began are part of its start, also when no tick is replayed.
            self.repeat_due_changes(|_| true);
        }
    }

    /// Returns warnings about what may make the replay end differently, and the scene with the edits it began with.
    fn restore_recorded_start(
        &mut self,
        recorded: &PlayRecording,
    ) -> Result<(Vec<String>, Rc<KeptScene>)> {
        let start = &recorded.start;
        let mut warnings = Vec::new();
        if recorded.game.as_deref() != self.game_name() {
            warnings.push(format!(
                "recorded with game module '{}', this engine runs '{}'",
                recorded.game.as_deref().unwrap_or_default(),
                self.game_name().unwrap_or_default()
            ));
        }
        if !recorded.unreplayable_changes.is_empty() {
            warnings.push(format!(
                "{} change(s) were made while recording (see unreplayable_changes); the replay does not repeat them \
                 and may end differently",
                recorded.unreplayable_changes.len()
            ));
        }
        let save = match &start.save {
            None => None,
            Some(save) => {
                let scope = if save.contains("scope") {
                    SaveScope::FastRestart
                } else {
                    SaveScope::Game
                };
                let contents = save_game_from_json(save.clone(), &self.world, scope)
                    .context("replay file: start_save")?;
                let dropped = contents.dropped.iter();
                warnings.extend(dropped.map(|dropped| format!("start_save: {dropped}")));
                Some(contents)
            }
        };
        let loaded_scope = save.as_ref().map(|save| save.scope);
        let kept_resources = self
            .world
            .read_game_resources(&start.kept_resources, FieldFilter::All)
            .context("replay file: start_kept_resources")?;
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
        let loaded = self.keep_scene(&start.scene).and_then(|(scene, skipped)| {
            if let Some(uuid) = skipped.first() {
                bail!("an edited entity {uuid} is not in the scene");
            }
            let file = scene_file_of(start.scene.path.clone(), &scene, save.is_some())?;
            self.load_world(file, &scene.instance_edits, save, start.uuid_counter)?;
            Ok(Rc::new(scene))
        });
        let scene = loaded
            .inspect_err(|_| {
                self.local_players = live_players;
                self.local_persons = live_persons;
            })
            .context("the recorded scene with start_scene_edits")?;
        self.sequence_preview = None;
        release_sounds(&mut self.world, Release::AllSounds);
        self.platform
            .set_local_player_count(start.local_players as usize);
        self.loaded_save = loaded_scope;
        for set in kept_resources {
            set(&mut self.world);
        }
        self.world.set_resource(SaveSlots {
            slots: start.save_slots.clone(),
        });
        self.world.begin_tuning_replay();
        for (name, file) in start.tuning.members() {
            let change = TuningChange::File(file.clone());
            if let Err(error) = self.replay_tuning_change(name, &change) {
                let problem = error.message;
                warnings.push(format!("tuning '{name}' was not restored: {problem}"));
            }
        }
        if let Err(error) = self.restore_screens(&start.ui_screens) {
            warnings.push(format!(
                "the UI screens were not restored: {}",
                error.message
            ));
        }
        if let Some(state) = self.world.resource_mut::<GameState>() {
            state.go_on_in(start.game_state, start.game_pause);
        }
        if self.world.entities().seed() != start.random_seed {
            self.set_random_seed(start.random_seed);
        }
        self.simulation.tick = start.tick;
        let played = self.played_time_mut();
        played.game_sec = start.game_sec;
        played.scene_ticks = start.scene_ticks;
        Ok((warnings, scene))
    }

    pub fn stop_replay(&mut self) {
        if let Replay::Running(running) = &self.replay {
            self.replay = Replay::Ended(EndedReplay {
                next_tick: running.next_tick,
                end_tick: running.end_tick,
                result: None,
            });
        }
        self.go_back_to_live_tunings();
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
                    self.replay_tuning_change(name, change),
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
        let Replay::Running(running) = std::mem::take(&mut self.replay) else {
            return;
        };
        self.simulation.paused = true;
        self.simulation.pending_steps = 0;
        // The end of a watched recording still shows with the tuning of its time, until it is left.
        let result = match &running.rewind {
            Some(origin) => self.finish_rewind(&running, origin),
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
        if matches == Some(false) {
            warn!("Replay finished at tick {tick}: state {outcome}");
        } else {
            info!("Replay finished at tick {tick}: state {outcome}");
        }
        json_object! {
            "end_tick": tick,
            "expected_state_hash": expected.cloned().unwrap_or_default(),
            "actual_state_hash": actual,
            "matches": matches,
        }
    }

    pub fn inspect_replay(&self) -> Json {
        let (phase, tick, tick_count, result) = match &self.replay {
            Replay::None => ("idle", 0, 0, None),
            Replay::Running(run) if run.rewind.is_some() => {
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
            "start_tick": play.map_or(self.simulation.tick, |play| play.start.tick),
            "tick_count": recorded_ticks,
            "duration_sec": recorded_ticks as f64 * self.config.tick_sec(),
            "full": play.is_some_and(|play| play.ticks.is_full()),
            "unreplayable_changes":
                unreplayable_changes_to_json(play.map_or(&[], |play| &play.unreplayable_changes)),
        };
        json_object! {
            "phase": phase,
            "tick": tick,
            "tick_count": tick_count,
            "result": result.cloned().unwrap_or_else(Json::object),
            "recording": recording,
        }
    }
}

fn scene_file_of(path: Option<String>, scene: &KeptScene, has_save: bool) -> Result<SceneFile> {
    let (text, root, level) = match &scene.text {
        SceneText::InLevel(level) if !has_save => {
            (scene.text.clone(), Json::Null, Some(level.clone()))
        }
        // A save is put into the whole scene.
        text => (SceneText::InMemory(text.read()?), scene.read()?, None),
    };
    Ok(SceneFile {
        path,
        text,
        root,
        stamp: None,
        level,
    })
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_long_play_keeps_every_keyframe_of_the_last_seconds_and_no_other() {
        let mut kept: Vec<f64> = Vec::new();
        let mut now_sec = 0.0;
        while now_sec < MAX_RECORDING_SEC {
            now_sec += KEYFRAME_EVERY_SEC;
            kept.push(now_sec);
            kept.drain(..count_old(&kept, |sec| *sec));
            let first_sec = (now_sec - KEYFRAMES_LAST_SEC).max(KEYFRAME_EVERY_SEC);
            assert_eq!(kept[0], first_sec);
            assert_eq!(kept.last(), Some(&now_sec));
            assert!(
                kept.windows(2)
                    .all(|pair| pair[1] - pair[0] == KEYFRAME_EVERY_SEC)
            );
        }
    }
}
