//! What a video tells besides its pictures: the input, the log, and where things were in each of its moments.

use std::collections::BTreeMap;

use log::Level;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::History;
use plana_core::math::{Quat, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue as _};
use plana_core::uuid::Uuid;
use plana_runtime::runtime::Runtime;
use plana_world::components::{ChildOf, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Without;

use crate::EditorCommands;

const MOMENTS_PER_SEC: u32 = 10;
const MAX_LOG_LINES: usize = 200;
const MAX_ENTITIES_IN_MOMENT: usize = 256;

/// What of the capture metadata changes from frame to frame.
const MOMENT_KEYS: &[&str] = &[
    "scene",
    "frame",
    "sim_tick",
    "sim_paused",
    "time_sec",
    "drawn_camera",
    "camera",
    "sequences",
];

#[derive(Clone, Copy)]
struct Place {
    position: WorldPosition,
    rotation: Quat,
}

impl Place {
    fn is_near(&self, other: &Self) -> bool {
        const MOVED_M: f64 = 1e-4;
        const SAME_ROTATION_DOT: f32 = 0.999_999;
        self.position.offset_from(other.position).length() < MOVED_M
            && self.rotation.dot(other.rotation).abs() > SAME_ROTATION_DOT
    }
}

/// Watches the frames of one video.
pub struct RecordingMetadata {
    frames_per_sec: u32,
    frames: u32,
    last_frame: Json,
    moments: Vec<Json>,
    /// Of the entities without a parent, in the last moment.
    places: BTreeMap<Uuid, Place>,
    log: Vec<Json>,
    log_lines_left_out: u64,
    last_log_sequence: u64,
}

impl RecordingMetadata {
    pub fn new(commands: &EditorCommands, frames_per_sec: u32) -> Self {
        Self {
            frames_per_sec,
            frames: 0,
            last_frame: Json::object(),
            moments: Vec::new(),
            places: BTreeMap::new(),
            log: Vec::new(),
            log_lines_left_out: 0,
            last_log_sequence: commands.history().last_sequence(),
        }
    }

    /// After each frame of the video.
    pub fn add_frame(&mut self, commands: &mut EditorCommands, is_last: bool) {
        let frame = self.frames;
        self.frames += 1;
        let at_sec = f64::from(frame) / f64::from(self.frames_per_sec);
        self.add_log(commands.history(), at_sec);
        let frames_per_moment = (self.frames_per_sec / MOMENTS_PER_SEC).max(1);
        if !is_last && !frame.is_multiple_of(frames_per_moment) {
            return;
        }
        let runtime = commands.runtime_mut();
        self.last_frame = runtime.capture_metadata();
        let times = runtime.frame_times();
        let mut moment = json_object! {
            "at_sec": at_sec,
            "frame_ms": times.frames.last_ms,
            "tick_ms": times.ticks.last_ms,
        };
        for key in MOMENT_KEYS {
            moment.set(key, self.last_frame[key].clone());
        }
        self.add_entities(runtime, &mut moment);
        self.moments.push(moment);
    }

    fn add_log(&mut self, history: &History, at_sec: f64) {
        let read = history.read(self.last_log_sequence, Level::Info, usize::MAX);
        self.last_log_sequence = read.last_sequence;
        let room = MAX_LOG_LINES - self.log.len();
        self.log_lines_left_out += read.evicted + read.entries.len().saturating_sub(room) as u64;
        for entry in read.entries.iter().take(room) {
            let mut line = json_object! {
                "at_sec": at_sec,
                "level": entry.level.as_str(),
                "category": &entry.category,
                "message": &entry.text,
            };
            if !entry.context.system.is_empty() {
                line.set("system", entry.context.system);
                line.set("tick", entry.context.tick);
            }
            self.log.push(line);
        }
    }

    /// The first moment has every entity without a parent, a later one those that moved or appeared since.
    fn add_entities(&mut self, runtime: &Runtime, moment: &mut Json) {
        let world = &runtime.world;
        let mut moved = Vec::new();
        let mut left_out = 0;
        let mut now = BTreeMap::new();
        for (entity, transform) in
            world.query_filtered::<(EntityId, &Transform), Without<ChildOf>>()
        {
            let Some(uuid) = world.entities().uuid(entity) else {
                continue;
            };
            let place = Place {
                position: transform.position,
                rotation: transform.rotation,
            };
            if let Some(before) = self
                .places
                .get(&uuid)
                .filter(|before| before.is_near(&place))
            {
                now.insert(uuid, *before);
                continue;
            }
            now.insert(uuid, place);
            if moved.len() == MAX_ENTITIES_IN_MOMENT {
                left_out += 1;
                continue;
            }
            moved.push(json_object! {
                "uuid": uuid.to_string(),
                "name": world.name_of(entity),
                "position": place.position.to_json(FieldFilter::All),
                "rotation": place.rotation.to_json(FieldFilter::All),
            });
        }
        let gone: Vec<_> = self
            .places
            .keys()
            .filter(|uuid| !now.contains_key(uuid))
            .map(Uuid::to_string)
            .collect();
        self.places = now;
        moment.set("entities", moved);
        if !gone.is_empty() {
            moment.set("entities_gone", gone);
        }
        if left_out > 0 {
            moment.set("entities_left_out", left_out);
        }
    }

    /// The capture metadata of the last frame, with the whole recording inside it.
    pub fn build(self, runtime: &Runtime) -> Json {
        let input = self.input_to_json(runtime);
        let mut recording = json_object! {
            "frames_per_sec": self.frames_per_sec,
            "frames": self.frames,
            "input": input,
            "moments": self.moments,
            "log": self.log,
            "log_lines_left_out": self.log_lines_left_out,
        };
        match runtime.build_replay() {
            Ok(replay) => recording.set("replay", replay),
            Err(error) => recording.set("no_replay", error.message),
        }
        let mut metadata = self.last_frame;
        metadata.set("recording", recording);
        metadata
    }

    /// In game time, like time_sec of a moment; what ended before the recording began is left out.
    fn input_to_json(&self, runtime: &Runtime) -> Vec<Json> {
        let start = self
            .moments
            .first()
            .and_then(|moment| moment["time_sec"].as_f64());
        let start_sec = start.unwrap_or_default();
        let inputs = runtime.recorded_play().inputs;
        inputs
            .iter()
            .filter(|span| span.end_sec >= start_sec)
            .map(|span| {
                json_object! {
                    "action": span.action.text(),
                    "start_time_sec": span.start_sec,
                    "end_time_sec": span.end_sec,
                }
            })
            .collect()
    }
}
