//! Shows a cutscene while the scene is edited. The simulation stays paused, so the game does not start; the sequence
//! jumps to any time with the request a game sends. While it plays, TimePause::SequencePreview lets only its clock,
//! sound and animation go on. What it moved goes away with the world that stopping it loads again.

use log::error;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::uuid::Uuid;
use plana_world::components::{
    GlobalTransform, SequenceAction, SequencePlayRequest, SequencePlayer, SequencePlayerRuntime,
};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;

use super::Runtime;
use crate::sequences::format::{SequenceDescription, TrackContent};
use crate::sequences::{SequenceInfo, SequenceService};

#[derive(Clone, Debug, PartialEq)]
pub struct SequencePreview {
    /// The entity with the SequencePlayer.
    pub player: Uuid,
    pub time_sec: f64,
    pub playing: bool,
}

pub(super) struct PreviewState {
    player: Uuid,
    pub playing: bool,
    /// Asked for, not shown yet.
    pub seek_sec: Option<f64>,
}

fn refused(problem: impl Into<String>) -> Error {
    Error::new(ErrorCode::Refused, problem)
}
fn not_found(problem: impl Into<String>) -> Error {
    Error::new(ErrorCode::NotFound, problem)
}

impl Runtime {
    /// `None` when the entity plays no sequence that loaded.
    pub fn describe_sequence(&self, player: EntityId) -> Option<SequenceInfo> {
        self.world.service::<SequenceService>()?.describe(player)
    }

    pub fn sequence_preview(&self) -> Option<SequencePreview> {
        let preview = self.sequence_preview.as_ref()?;
        let player = self.world.entities().find_by_uuid(preview.player);
        let run = player.and_then(|player| self.world.get::<SequencePlayerRuntime>(player));
        let shown_sec = run.map_or(0.0, |run| f64::from(run.time_sec));
        Some(SequencePreview {
            player: preview.player,
            time_sec: preview.seek_sec.unwrap_or(shown_sec),
            playing: preview.playing,
        })
    }

    /// Shows a moment of a cutscene, or plays from there; without a time, from where it stands.
    pub fn preview_sequence(
        &mut self,
        player: Uuid,
        time_sec: Option<f64>,
        playing: bool,
    ) -> Result<()> {
        let is_editing = self.simulation.paused && self.play_start.is_none();
        if !is_editing || self.replay.running().is_some() {
            return Err(refused(
                "a sequence preview runs only while editing: stop play first (sim_stop)",
            ));
        }
        if time_sec.is_some_and(|time_sec| !time_sec.is_finite() || time_sec < 0.0) {
            return Err(Error::new(
                ErrorCode::InvalidData,
                "time_sec must be a time from 0",
            ));
        }
        let entity = self.world.entities().find_by_uuid(player);
        let component = entity
            .and_then(|entity| Some((entity, self.world.get::<SequencePlayer>(entity)?.clone())));
        let Some((entity, component)) = component else {
            return Err(not_found(format!("entity {player} has no SequencePlayer")));
        };
        let Some(path) = component.sequence else {
            return Err(not_found(format!(
                "the SequencePlayer of entity {player} names no sequence"
            )));
        };
        let service = self.world.service_mut::<SequenceService>();
        let sequence = service.and_then(|service| service.get_or_load(&path));
        let Some(sequence) = sequence else {
            return Err(not_found(format!("sequence '{path}' did not load")));
        };
        self.spawn_stand_ins(entity, &sequence);
        self.world.send_request(SequencePlayRequest {
            target: self.world.entities().make_ref(entity),
            action: match (time_sec, playing) {
                (Some(_), true) => SequenceAction::PlayFrom,
                (Some(_), false) => SequenceAction::HoldAt,
                (None, true) => SequenceAction::Resume,
                (None, false) => SequenceAction::Pause,
            },
            time_sec: time_sec.unwrap_or_default() as f32,
        });
        self.sequence_preview = Some(PreviewState {
            player,
            playing,
            seek_sec: time_sec,
        });
        Ok(())
    }

    /// The game binds what it spawns while it plays; a preview spawns a stand-in where the player stands.
    fn spawn_stand_ins(&mut self, player: EntityId, sequence: &SequenceDescription) {
        let place = self.world.expect::<GlobalTransform>(player);
        let (position, rotation) = (place.position, place.rotation);
        for track in &sequence.tracks {
            let (
                Some(name),
                TrackContent::Animation {
                    preview_prefab: Some(prefab),
                    ..
                },
            ) = (track.name, &track.content)
            else {
                continue;
            };
            let bindings = &self.world.expect::<SequencePlayer>(player).bindings;
            let bound = bindings.get(&name);
            if bound.is_some_and(|bound| self.world.entities().resolve(bound).is_some()) {
                continue;
            }
            let options = SpawnOptions::at(position)
                .with_rotation(rotation)
                .with_name(name.text());
            let stand_in = self.world.commands().spawn_prefab(prefab, options);
            if let Some(component) = self.world.get_mut::<SequencePlayer>(player) {
                component.bindings.insert(name, stand_in);
            }
        }
        self.world.apply_commands();
        self.world.sync_transforms();
    }

    /// A sequence that ends gives its camera back. A preview stops one step earlier, so that the last picture stays.
    pub(super) fn stop_preview_at_end(&mut self, step_sec: f64) {
        let Some(preview) = &mut self.sequence_preview else {
            return;
        };
        if !preview.playing || preview.seek_sec.is_some() {
            return;
        }
        let player = self.world.entities().find_by_uuid(preview.player);
        let run = player
            .and_then(|player| Some((player, self.world.get::<SequencePlayerRuntime>(player)?)));
        let Some((player, run)) = run else {
            preview.playing = false;
            return;
        };
        let next_sec = f64::from(run.time_sec) + step_sec;
        if !run.clips_ready || next_sec < f64::from(run.duration_sec) {
            return;
        }
        preview.playing = false;
        let duration_sec = run.duration_sec;
        self.world.send_request(SequencePlayRequest {
            target: self.world.entities().make_ref(player),
            action: SequenceAction::HoldAt,
            time_sec: duration_sec,
        });
    }

    pub(super) fn is_preview_playing(&self) -> bool {
        self.sequence_preview
            .as_ref()
            .is_some_and(|preview| preview.playing)
    }

    /// The play starts from the scene, not from the moment that was shown.
    pub(super) fn end_preview_before_play(&mut self) {
        let pending_steps = self.simulation.pending_steps;
        let paused = self.simulation.paused;
        if self.sequence_preview.is_none() || (paused && pending_steps == 0) {
            return;
        }
        if let Err(problem) = self.stop_play() {
            let problem = problem.message;
            error!("Play did not start after a sequence preview: {problem}");
            self.simulation.paused = true;
            self.simulation.pending_steps = 0;
            return;
        }
        self.simulation.paused = paused;
        self.simulation.pending_steps = pending_steps;
    }
}
