//! Reads `.sequence.json`: a cutscene as tracks that move the entities a SequencePlayer links to them.

use std::collections::BTreeSet;

use plana_core::angle::Degrees;
use plana_core::asset_path::{AnimationClipPath, PrefabPath, SoundPath};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, mix, quat_from_pitch_yaw_roll_deg, slerp_shortest};
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::string_id::StringId;
use plana_platform::json_library::JsonDocument;
use plana_world::NamedEnum;
use plana_world::sound_category::SoundCategory;

const SCHEMA_VERSION: i32 = 1;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum TrackType {
    Camera,
    Animation,
    Light,
    Audio,
}

#[derive(Clone, Debug, PartialEq)]
pub struct SequenceTrack {
    /// What the Bindings of the player link an entity to; empty for some sounds.
    pub name: StringId,
    pub content: TrackContent,
}

#[derive(Clone, Debug, PartialEq)]
pub enum TrackContent {
    /// Seen from the entity of the player.
    CameraKeys(Vec<CameraKey>),
    CameraClip(AnimationClipPath),
    Animation {
        clip: AnimationClipPath,
        /// Stands in for the entity while the sequence is previewed without the game that spawns it.
        preview_prefab: Option<PrefabPath>,
    },
    Light(AnimationClipPath),
    Audio {
        sound: SoundPath,
        category: SoundCategory,
        /// Where in the sound the sequence starts; below 0 the sound starts later.
        offset_sec: f32,
    },
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CameraKey {
    pub time_sec: f32,
    pub pose: CameraPose,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CameraPose {
    pub position: Vec3,
    pub rotation: Quat,
    pub fov_y: Option<Degrees>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct SequenceDescription {
    pub lock_player_input: bool,
    /// The last picture stays, and the camera with it.
    pub hold_at_end: bool,
    pub tracks: Vec<SequenceTrack>,
}

impl SequenceTrack {
    pub fn track_type(&self) -> TrackType {
        match self.content {
            TrackContent::CameraKeys(_) | TrackContent::CameraClip(_) => TrackType::Camera,
            TrackContent::Animation { .. } => TrackType::Animation,
            TrackContent::Light(_) => TrackType::Light,
            TrackContent::Audio { .. } => TrackType::Audio,
        }
    }
    pub fn clip(&self) -> Option<&AnimationClipPath> {
        match &self.content {
            TrackContent::CameraClip(clip)
            | TrackContent::Animation { clip, .. }
            | TrackContent::Light(clip) => Some(clip),
            TrackContent::CameraKeys(_) | TrackContent::Audio { .. } => None,
        }
    }
}

impl JsonDocument for SequenceDescription {
    const NAME: &str = "Sequence";

    fn parse(root: &Json, path: &str) -> Result<Self> {
        let sequence = read_object(root, path, |reader| {
            if reader.required::<i32>("SchemaVersion")? != SCHEMA_VERSION {
                let expected = format!("expected {SCHEMA_VERSION}");
                return Err(reader.error("SchemaVersion", expected));
            }
            if !reader.has("Tracks") {
                return Err(reader.error("Tracks", "missing required key"));
            }
            Ok(Self {
                lock_player_input: reader.get_or_default("LockPlayerInput")?,
                hold_at_end: reader.get_or_default("HoldAtEnd")?,
                tracks: reader.array("Tracks", read_track)?,
            })
        })?;
        sequence.check_tracks(path)?;
        Ok(sequence)
    }

    fn inspect(&self, out: &mut Json) {
        let tracks = self.tracks.iter().map(|track| {
            json_object! { "Name": track.name.text(), "Type": track.track_type().name() }
        });
        out.set("Tracks", tracks.collect::<Vec<_>>());
        out.set("LockPlayerInput", self.lock_player_input);
        out.set("HoldAtEnd", self.hold_at_end);
    }
}

impl SequenceDescription {
    fn check_tracks(&self, path: &str) -> Result<()> {
        let mut names = BTreeSet::new();
        for (index, track) in self.tracks.iter().enumerate() {
            let name = track.name;
            if !name.is_empty() && !names.insert(name) {
                bail!("{path}.Tracks[{index}].Name: '{name}' names another track too");
            }
        }
        let is_camera = |track: &&SequenceTrack| track.track_type() == TrackType::Camera;
        if self.tracks.iter().filter(is_camera).count() > 1 {
            bail!("{path}.Tracks: one Camera track per sequence (cut with two keys at one time)");
        }
        Ok(())
    }
}

fn read_track(reader: &JsonObjectReader) -> Result<SequenceTrack> {
    let name: StringId = reader.get_or_default("Name")?;
    let track_type: TrackType = reader.required("Type")?;
    let clip: Option<AnimationClipPath> = reader.get("Clip")?;
    let sound: Option<SoundPath> = reader.get("Sound")?;
    let category: Option<SoundCategory> = reader.get("SoundCategory")?;
    let offset_sec: Option<f32> = reader.get("OffsetSec")?;
    let preview_prefab: Option<PrefabPath> = reader.get("PreviewPrefab")?;
    let keys = reader.array("Keys", read_key)?;

    if preview_prefab.is_some() && track_type != TrackType::Animation {
        return Err(reader.error(
            "PreviewPrefab",
            "only an Animation track has a PreviewPrefab",
        ));
    }
    if track_type == TrackType::Audio {
        let (Some(sound), None, true) = (sound, clip, keys.is_empty()) else {
            return Err(reader.error("Type", "an Audio track has a sound and no clip or keys"));
        };
        let content = TrackContent::Audio {
            sound,
            category: category.unwrap_or(SoundCategory::Music),
            offset_sec: offset_sec.unwrap_or(0.0),
        };
        return Ok(SequenceTrack { name, content });
    }
    if sound.is_some() || category.is_some() || offset_sec.is_some() {
        return Err(reader.error("Type", "only an Audio track has a sound"));
    }
    if name.is_empty() {
        let expected = "names the entity it moves, as the player's Bindings link it";
        return Err(reader.error("Name", expected));
    }
    let content = match (track_type, clip) {
        (TrackType::Camera, None) if !keys.is_empty() => {
            check_keys(reader, &keys)?;
            TrackContent::CameraKeys(keys)
        }
        (TrackType::Camera, Some(clip)) if keys.is_empty() => TrackContent::CameraClip(clip),
        (TrackType::Camera, _) => {
            return Err(reader.error("Type", "a Camera track has either clip or keys"));
        }
        (TrackType::Light, Some(clip)) if keys.is_empty() => TrackContent::Light(clip),
        (_, Some(clip)) if keys.is_empty() => TrackContent::Animation {
            clip,
            preview_prefab,
        },
        _ => {
            let name = track_type.name();
            return Err(reader.error("Type", format!("a {name} track has a clip and no keys")));
        }
    };
    Ok(SequenceTrack { name, content })
}

fn read_key(reader: &JsonObjectReader) -> Result<CameraKey> {
    let time_sec: f32 = reader.required("TimeSec")?;
    if time_sec < 0.0 {
        return Err(reader.error("TimeSec", "must be a time from 0"));
    }
    let fov_y = reader.get("FovYDeg")?.map(Degrees);
    if fov_y.is_some_and(|fov_y| fov_y.0 <= 0.0) {
        return Err(reader.error("FovYDeg", "must be above 0"));
    }
    Ok(CameraKey {
        time_sec,
        pose: CameraPose {
            position: reader.required("Position")?,
            rotation: quat_from_pitch_yaw_roll_deg(reader.get_or_default("Rotation")?),
            fov_y,
        },
    })
}

fn check_keys(reader: &JsonObjectReader, keys: &[CameraKey]) -> Result<()> {
    for (index, pair) in keys.windows(2).enumerate() {
        if pair[1].time_sec < pair[0].time_sec {
            let index = index + 1;
            return Err(reader.error("Keys", format!("[{index}]: keys go in time order")));
        }
    }
    for (index, group) in keys.windows(3).enumerate() {
        if group[0].time_sec == group[2].time_sec {
            let index = index + 2;
            let problem = format!("[{index}]: at most two keys (a cut) share a time");
            return Err(reader.error("Keys", problem));
        }
    }
    Ok(())
}

/// The pose at a time; at a cut, the one after it. `None` without keys.
pub fn sample_keys(keys: &[CameraKey], time_sec: f32) -> Option<CameraPose> {
    let after = keys.partition_point(|key| key.time_sec <= time_sec);
    let (Some(from), Some(to)) = (
        after.checked_sub(1).map(|before| keys[before]),
        keys.get(after),
    ) else {
        let nearest = if after == 0 {
            keys.first()
        } else {
            keys.last()
        };
        return nearest.map(|key| key.pose);
    };
    let alpha = (time_sec - from.time_sec) / (to.time_sec - from.time_sec);
    let (from, to) = (from.pose, to.pose);
    let blended_fov = from.fov_y.zip(to.fov_y);
    Some(CameraPose {
        position: mix(from.position, to.position, alpha),
        rotation: slerp_shortest(from.rotation, to.rotation, alpha),
        fov_y: blended_fov
            .map(|(from, to)| Degrees(mix(from.0, to.0, alpha)))
            .or(from.fov_y),
    })
}

pub fn key_cut_times(keys: &[CameraKey]) -> impl Iterator<Item = f32> + '_ {
    keys.windows(2)
        .filter(|pair| pair[0].time_sec == pair[1].time_sec)
        .map(|pair| pair[1].time_sec)
}
