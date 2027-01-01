//! Going back, and forth again, in a play.

use std::rc::Rc;

use log::{info, warn};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::sections;
use plana_physics::teleports::teleport_to_edited_transform;
use plana_render_extract::ParticleInstances;
use plana_world::prefab::authoring::apply_instance_edits;
use plana_world::scene::edits::SceneEditSet;
use plana_world::scene::{apply_world_difference, load_scene_with};
use plana_world::time::FixedTime;
use plana_world::world::World;

use super::{
    InputRecorder, Keyframe, RecordedChange, RecordedPlay, Recording, RewindPosition,
    RewindTimeline, RunningReplay, StartedRewind, TICKS_COPIED_AHEAD,
};
use crate::config::InputRecording;
use crate::recording::{KeptScene, OutsideChange, PlayRecording};
use crate::runtime::Runtime;
use crate::sounds::{Release, release_sounds};

impl Runtime {
    pub(in crate::runtime) fn capture_keyframe_if_due(&mut self) {
        if self.config.input_recording != InputRecording::InputAndKeyframes
            || self.replay.is_rewinding()
        {
            return;
        }
        let Some(recording) = &mut self.recorder.recording else {
            return;
        };
        recording.keyframes.dropped.pop();
        let time_sec = recording.time_sec;
        // Both in one tick would make a frame late.
        let navigation = self.world.resource::<NavigationState>();
        let waits = navigation.is_some_and(NavigationState::began_rebuild_in_this_tick);
        let left_sec = recording.keyframes.due_sec() - time_sec;
        if left_sec > 0.0 {
            let left_ticks = (left_sec / self.config.tick_sec()).ceil() as usize;
            if let Some(part) = TICKS_COPIED_AHEAD.checked_sub(left_ticks) {
                let copy = self.world.copy_ahead(part, TICKS_COPIED_AHEAD);
                recording.copied_ahead.push(copy);
            }
            return;
        }
        if waits {
            return;
        }
        let (recorded_ticks, replayed_changes) = (
            recording.play.ticks.tick_count(),
            recording.play.replayed_changes.len(),
        );
        let made = sections::time("replay.make_keyframe", || {
            self.make_keyframe(time_sec, recorded_ticks, replayed_changes)
        });
        match made {
            Ok(keyframe) => {
                if let Some(recording) = &mut self.recorder.recording {
                    recording.copied_ahead.clear();
                    recording.keyframes.add(keyframe);
                }
            }
            Err(error) => warn!(
                "No point to rewind to at {time_sec:.1} s: {}",
                error.message
            ),
        }
    }

    /// How many edits and writes of its file made the scene.
    pub(super) fn scene_revision(&self) -> (u64, u64) {
        let edits = &self.scene.edits;
        (edits.record_count(), edits.file_revision())
    }

    fn make_keyframe(
        &self,
        time_sec: f64,
        recorded_ticks: u64,
        replayed_changes: usize,
    ) -> Result<Keyframe> {
        let effects = self.world.resource::<ParticleInstances>();
        let particle_lifetime_sec =
            effects.map_or(0.0, |effects| f64::from(effects.longest_lifetime_sec()));
        let scene_revision = self.scene_revision();
        let recording = self.recorder.recording.as_ref();
        let known = recording.and_then(|recording| recording.find_scene(scene_revision));
        let scene = match known {
            Some(scene) => scene.clone(),
            None => Rc::new(sections::time("replay.copy_scene", || {
                self.keep_open_scene()
            })?),
        };
        Ok(Keyframe {
            recorded_ticks,
            replayed_changes,
            time_sec,
            tick: self.simulation.tick,
            local_players: self.local_players,
            world: sections::time("replay.copy_world", || self.world.capture_snapshot())?,
            open_screens: self.ui.copy_open_screens(),
            scene,
            scene_revision,
            prefabs: self.world.prefabs.clone(),
            particles_gone_at_sec: time_sec + particle_lifetime_sec,
        })
    }

    fn restore_keyframe(&mut self, saved: &Keyframe) -> Result<()> {
        self.world.restore_snapshot(&saved.world)?;
        self.bring_prefabs_up_to_date(saved)?;
        release_sounds(&mut self.world, Release::AllSounds);
        self.drop_drawn_particles();
        self.restore_screens(&saved.open_screens)?;
        self.start_time_and_motion_anew();
        self.simulation.tick = saved.tick;
        self.set_local_players(saved.local_players);
        // The keyframe was taken before the FrameUpdate stage of its tick ran.
        let time = self.world.resource::<FixedTime>();
        let tick_sec = time.map_or(0.0, |time| f64::from(time.delta_sec));
        self.run_undrawn_frame_update(tick_sec)
    }

    /// A prefab file that changed since stays as it is now, in the instances of that time too.
    fn bring_prefabs_up_to_date(&mut self, saved: &Keyframe) -> Result<()> {
        let now = std::mem::replace(&mut self.world.prefabs, saved.prefabs.clone());
        if !self.with_whole_level(|runtime| runtime.world.take_prefabs(now))? {
            return Ok(());
        }
        let mut edits = SceneEditSet::default();
        for (uuid, made) in saved.scene.instance_edits.iter() {
            if self.world.entities().find_by_uuid(uuid).is_some() {
                edits.set(uuid, made.clone());
            }
        }
        apply_instance_edits(&mut self.world, &edits)?;
        self.world.sync_transforms();
        Ok(())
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
            return Err(Error::refused(
                "other machines play along; leave the multiplayer game to rewind",
            ));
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
            return Err(Error::refused(format!(
                "only the first {recorded_sec:.0} s of this play were recorded; rewind to a time in them"
            )));
        }
        let end_tick = recorded.ticks.count_ticks_until(wanted_sec);
        self.world.begin_tuning_replay();

        let keyframe = self.restore_keyframe_before(end_tick);
        let (warnings, scene) = if let Some(from) = &keyframe {
            (Vec::new(), from.scene.clone())
        } else {
            let edits = self.scene.edits.clone();
            let text = self.scene.text.clone();
            let restored = self.restore_recorded_start(&recorded);
            self.scene.edits = edits;
            self.scene.text = text;
            if restored.is_err() {
                self.rewind = None;
                self.go_back_to_live_tunings();
            } else if let Some(rewind) = &mut self.rewind {
                rewind.scene_generation = self.scene.generation;
            }
            restored?
        };
        let next_tick = keyframe.as_ref().map_or(0, |from| from.recorded_ticks);
        self.run_replay(RunningReplay {
            next_tick,
            next_change: keyframe.as_ref().map_or(0, |from| from.replayed_changes),
            fast_until_tick: end_tick,
            end_tick,
            rewind: Some(scene),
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
            return Err(Error::refused(
                "nothing to rewind: no game time has passed since the scene started",
            ));
        };
        Ok(RewindTimeline {
            recorded: Rc::new(self.finish_recording()?),
            keyframes: recording.keyframes.clone(),
            length_sec,
            scene_generation: self.scene.generation,
        })
    }

    /// Restores the last keyframe before the tick that fits, and the recording as it was then.
    fn restore_keyframe_before(&mut self, end_tick: u64) -> Option<Rc<Keyframe>> {
        let rewind = self.rewind.as_ref()?;
        let end_sec = rewind.recorded.ticks.time_sec(end_tick);
        let is_usable = |keyframe: &Rc<Keyframe>| {
            keyframe.recorded_ticks <= end_tick && keyframe.particles_gone_at_sec <= end_sec
        };
        let index = rewind.keyframes.kept.iter().rposition(is_usable)?;
        let mut keyframes = rewind.keyframes.clone();
        keyframes.kept.truncate(index + 1);
        let from = keyframes.kept[index].clone();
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

    pub(super) fn finish_rewind(&mut self, running: &RunningReplay, from: &KeptScene) -> Json {
        if let (Some(rewind), Some(recording)) = (&self.rewind, &mut self.recorder.recording) {
            let mut keyframes = rewind.keyframes.clone();
            keyframes
                .kept
                .retain(|keyframe| keyframe.recorded_ticks <= running.end_tick);
            recording.keyframes = keyframes;
        }
        self.go_back_to_live_tunings();
        if let Err(error) = self.put_later_edits_into_world(from) {
            let problem = error.message;
            warn!(
                "The rewound world lacks the edits made after the time it started from: {problem}"
            );
        }
        let time_sec = running.recorded.ticks.time_sec(running.end_tick);
        info!("Rewound to {time_sec:.2} s of game time");
        json_object! { "end_tick": self.simulation.tick }
    }

    /// A rewind goes back to a world without the edits made after `from`, but the open scene keeps them.
    fn put_later_edits_into_world(&mut self, from: &KeptScene) -> Result<()> {
        let now = self.keep_open_scene()?;
        if now.text.is_same(&from.text)
            && now.instance_edits.to_json() == from.instance_edits.to_json()
        {
            return Ok(());
        }
        // Replaying from the start does not make these edits.
        if let Some(recording) = &mut self.recorder.recording {
            recording.note_unreplayable("scene_edit");
        }
        let before = self.make_scratch_world(&from.read()?, &from.instance_edits)?;
        let after = self.make_scratch_world(&now.read()?, &now.instance_edits)?;
        self.with_whole_level(|runtime| {
            let world = &mut runtime.world;
            for moved in apply_world_difference(world, &before, &after)? {
                teleport_to_edited_transform(world, moved);
            }
            world.sync_transforms();
            Ok(())
        })
    }

    pub(in crate::runtime) fn make_scratch_world(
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
        let seeking = self.replay.running().filter(|run| run.rewind.is_some());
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
