//! What the time of the Timeline page belongs to: a cutscene of the scene while it is edited, and otherwise the play
//! that a rewind goes back over.

use std::collections::BTreeMap;

use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_runtime::runtime::Runtime;
use plana_runtime::sequences::format::TrackType;
use plana_world::components::SequencePlayer;
use plana_world::entity::EntityId;
use plana_world::input::actions::{InputAxis2dBinding, InputBindingsParams};

use crate::context::EditorContext;
use crate::play::PlayState;

/// A longer play scrolls sideways.
const REWIND_WINDOW_SEC: f64 = 30.0;

/// Something on a track, from the start of the timeline. One that ends where it starts is a moment.
#[derive(Clone, Debug, Default, PartialEq)]
pub(super) struct Block {
    pub start_sec: f64,
    pub end_sec: f64,
    pub label: String,
}

#[derive(Clone, Debug, PartialEq)]
pub(super) struct Track {
    pub name: String,
    /// String key.
    pub icon: &'static str,
    pub blocks: Vec<Block>,
}

/// How the source stands now.
#[derive(Clone, Debug, Default)]
pub(super) struct Seen {
    pub length_sec: f64,
    pub time_sec: f64,
    /// How much shows at once. `None` shows it whole.
    pub window_sec: Option<f64>,
    pub is_playing: bool,
    /// It still moves to where it was asked to go.
    pub is_busy: bool,
    pub has_camera: bool,
    /// String key: what the timeline is, or why it is empty.
    pub note: &'static str,
    pub tracks: Vec<Track>,
}

#[derive(Clone, Copy, Debug)]
pub(super) enum Move {
    To(f64),
    ToStart,
    StepBack,
    PlayOrPause,
    StepForward,
    ToEnd,
}

/// The first key of the action, the one a keyboard player presses: "Space", or "KeyW KeyA KeyS KeyD" for a 2D axis.
fn describe_action_keys(
    inputs: &InputBindingsParams,
    context: StringId,
    action: StringId,
) -> String {
    let axis = inputs.contexts.get(&context);
    let Some(axis) = axis.and_then(|context| context.axes_2d.get(&action)) else {
        let keys = inputs.find_action_keys(context, action);
        return keys.first().map_or("", |key| key.name()).to_owned();
    };
    let keys = [&axis.up, &axis.left, &axis.down, &axis.right];
    let names = keys.iter().filter_map(|keys| Some(keys.0.first()?.name()));
    names.collect::<Vec<_>>().join(" ")
}

/// Looking around with the mouse hardly ever stops, so it gets no track.
fn is_mouse_axis(inputs: &InputBindingsParams, name: StringId) -> bool {
    let mut contexts = inputs.contexts.values();
    contexts.any(|context| {
        context
            .axes_2d
            .get(&name)
            .is_some_and(InputAxis2dBinding::reads_mouse)
    })
}

/// One track for each input action in the order of its first use, and one for the changes made from outside.
fn list_rewind_tracks(cx: &EditorContext) -> Vec<Track> {
    let runtime = cx.runtime();
    let play = runtime.recorded_play();
    let bindings = runtime.world.tuning::<InputBindingsParams>();
    let context = runtime.input_context();
    let mut tracks: Vec<Track> = Vec::new();
    let mut places = BTreeMap::new();
    let spans = play.inputs.iter();
    for span in spans.filter(|span| !is_mouse_axis(bindings, span.action)) {
        let place = *places.entry(span.action).or_insert_with(|| {
            let action = span.action.text();
            let keys = describe_action_keys(bindings, context, span.action);
            tracks.push(Track {
                name: if keys.is_empty() {
                    action.to_owned()
                } else {
                    format!("{action} · {keys}")
                },
                icon: "editor.icon.timeline",
                blocks: Vec::new(),
            });
            tracks.len() - 1
        });
        tracks[place].blocks.push(Block {
            start_sec: span.start_sec,
            end_sec: span.end_sec,
            label: String::new(),
        });
    }
    if !play.changes.is_empty() {
        let changes = play.changes.into_iter().map(|change| Block {
            start_sec: change.time_sec,
            end_sec: change.time_sec,
            label: change.label,
        });
        tracks.push(Track {
            name: cx.text("editor.timeline.changes_track"),
            icon: "editor.icon.details",
            blocks: changes.collect(),
        });
    }
    tracks
}

fn read_rewind(cx: &EditorContext) -> Seen {
    let rewind = cx.runtime().rewind_position();
    let is_playing = cx.play_state() == PlayState::Playing;
    let is_empty = rewind.length_sec <= 0.0;
    let note = if rewind.seeking {
        "editor.timeline.rewinding"
    } else if is_empty {
        "editor.timeline.empty"
    } else if rewind.past_recording {
        "editor.timeline.full"
    } else if rewind.since_scene_load {
        "editor.timeline.since_load"
    } else if is_playing {
        "editor.timeline.recording"
    } else {
        "editor.timeline.paused"
    };
    Seen {
        length_sec: rewind.length_sec,
        time_sec: rewind.current_sec,
        window_sec: Some(REWIND_WINDOW_SEC),
        is_playing,
        is_busy: rewind.seeking,
        has_camera: false,
        note,
        tracks: if is_empty {
            Vec::new()
        } else {
            list_rewind_tracks(cx)
        },
    }
}

/// The Outliner's icons of the same kinds of entities.
fn track_icon(track_type: TrackType) -> &'static str {
    match track_type {
        TrackType::Camera => "editor.icon.entity_camera",
        TrackType::Animation => "editor.icon.entity_character",
        TrackType::Light => "editor.icon.entity_light",
        TrackType::Audio => "editor.icon.entity_sound",
    }
}

fn read_sequence(runtime: &Runtime, player: EntityId) -> Seen {
    let Some(sequence) = runtime.describe_sequence(player) else {
        return Seen {
            note: "editor.timeline.sequence_missing",
            ..Seen::default()
        };
    };
    let uuid = runtime.world.entities().uuid(player);
    let preview = runtime.sequence_preview();
    let shown = preview.filter(|preview| Some(preview.player) == uuid);
    let tracks = sequence.tracks.into_iter().map(|track| Track {
        name: (track.name)
            .map_or(track.track_type.name(), StringId::text)
            .to_owned(),
        icon: track_icon(track.track_type),
        blocks: track
            .spans
            .into_iter()
            .map(|span| Block {
                start_sec: span.start_sec,
                end_sec: span.end_sec,
                label: span.label,
            })
            .collect(),
    });
    Seen {
        length_sec: sequence.length_sec,
        time_sec: shown
            .as_ref()
            .map_or(0.0, |shown| shown.time_sec.min(sequence.length_sec)),
        window_sec: None,
        is_playing: shown.as_ref().is_some_and(|shown| shown.playing),
        is_busy: false,
        has_camera: true,
        note: if shown.is_some() {
            "editor.timeline.sequence_shown"
        } else {
            "editor.timeline.sequence"
        },
        tracks: tracks.collect(),
    }
}

impl EditorContext<'_> {
    /// The cutscene of the Timeline page: the selected one, or the one that is shown, or any of the scene.
    fn find_timeline_sequence(&self) -> Option<EntityId> {
        if self.play_state() != PlayState::Editing {
            return None;
        }
        let world = self.world();
        let is_player = |entity: &EntityId| world.has::<SequencePlayer>(*entity);
        let shown = || {
            let preview = self.runtime().sequence_preview()?;
            world.entities().find_by_uuid(preview.player)
        };
        let selected = self.selection.active().filter(is_player);
        selected.or_else(shown).or_else(|| {
            world
                .query::<(EntityId, &SequencePlayer)>()
                .first()
                .map(|(entity, _)| entity)
        })
    }

    pub(super) fn read_timeline(&self) -> Seen {
        match self.find_timeline_sequence() {
            Some(player) => read_sequence(self.runtime(), player),
            None => read_rewind(self),
        }
    }

    pub(super) fn move_timeline(&mut self, to: Move) {
        if let Some(player) = self.find_timeline_sequence() {
            self.move_sequence(player, to);
            return;
        }
        match to {
            Move::To(sec) => self.rewind_to(sec),
            Move::ToStart => self.rewind_to(0.0),
            Move::StepBack => self.step_back_one_tick(),
            Move::PlayOrPause => self.toggle_pause(),
            Move::StepForward => self.step_one_tick(),
            Move::ToEnd if self.play_state() == PlayState::Paused => {
                self.rewind_to(self.runtime().rewind_position().length_sec);
            }
            Move::ToEnd => {}
        }
    }

    /// The next tick shows it.
    fn move_sequence(&mut self, player: EntityId, to: Move) {
        let now = read_sequence(self.runtime(), player);
        let step_sec = self.runtime().config().tick_sec();
        let (sec, is_playing) = match to {
            Move::To(sec) => (Some(sec), false),
            Move::ToStart => (Some(0.0), now.is_playing),
            Move::StepBack => (Some(now.time_sec - step_sec), false),
            // At the end it plays from the start again.
            Move::PlayOrPause => {
                let is_at_end = now.time_sec >= now.length_sec;
                (is_at_end.then_some(0.0), !now.is_playing)
            }
            Move::StepForward => (Some(now.time_sec + step_sec), false),
            Move::ToEnd => (Some(now.length_sec), false),
        };
        let sec = sec.map(|sec| sec.clamp(0.0, now.length_sec));
        let Some(player) = self.world().entities().uuid(player) else {
            return;
        };
        if let Err(error) = self.runtime_mut().preview_sequence(player, sec, is_playing) {
            self.show_error(error.message);
        }
    }

    /// A cutscene with a camera is shown.
    pub(crate) fn is_sequence_camera_shown(&self) -> bool {
        let runtime = self.runtime();
        let sequence = runtime.sequence_preview().and_then(|preview| {
            let player = runtime.world.entities().find_by_uuid(preview.player)?;
            runtime.describe_sequence(player)
        });
        sequence.is_some_and(|sequence| {
            let mut tracks = sequence.tracks.iter();
            tracks.any(|track| track.track_type == TrackType::Camera)
        })
    }
}
