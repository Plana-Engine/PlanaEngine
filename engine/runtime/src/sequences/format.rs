//! Reads `.sequence.json`: a cutscene as tracks that move the entities a SequencePlayer links to them.

use std::collections::BTreeSet;

use plana_audio::SoundCategory;
use plana_core::angle::Degrees;
use plana_core::asset_path::{AnimationClipPath, PrefabPath, SoundPath};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, quat_from_pitch_yaw_roll_deg};
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::string_id::StringId;
use plana_world::NamedEnum;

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
    /// What the Bindings of the player link an entity to; only a sound may do without.
    pub name: Option<StringId>,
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
            if reader.required::<i32>("schema_version")? != SCHEMA_VERSION {
                let expected = format!("expected {SCHEMA_VERSION}");
                return Err(reader.error("schema_version", expected));
            }
            if !reader.has("tracks") {
                return Err(reader.error("tracks", "missing required key"));
            }
            Ok(Self {
                lock_player_input: reader.get_or_default("lock_player_input")?,
                hold_at_end: reader.get_or_default("hold_at_end")?,
                tracks: reader.array("tracks", read_track)?,
            })
        })?;
        sequence.check_tracks(path)?;
        Ok(sequence)
    }

    fn inspect(&self, out: &mut Json) {
        let tracks = self.tracks.iter().map(|track| {
            json_object! { "name": track.name.map_or("", StringId::text), "type": track.track_type().name() }
        });
        out.set("tracks", tracks.collect::<Vec<_>>());
        out.set("lock_player_input", self.lock_player_input);
        out.set("hold_at_end", self.hold_at_end);
    }
}

impl SequenceDescription {
    fn check_tracks(&self, path: &str) -> Result<()> {
        let mut names = BTreeSet::new();
        for (index, track) in self.tracks.iter().enumerate() {
            if let Some(name) = track.name.filter(|&name| !names.insert(name)) {
                bail!("{path}.tracks[{index}].name: '{name}' names another track too");
            }
        }
        let is_camera = |track: &&SequenceTrack| track.track_type() == TrackType::Camera;
        if self.tracks.iter().filter(is_camera).count() > 1 {
            bail!("{path}.tracks: one Camera track per sequence (cut with two keys at one time)");
        }
        Ok(())
    }
}

fn read_track(reader: &JsonObjectReader) -> Result<SequenceTrack> {
    let name = reader.get::<StringId>("name")?;
    let track_type: TrackType = reader.required("type")?;
    let clip: Option<AnimationClipPath> = reader.get("clip")?;
    let sound: Option<SoundPath> = reader.get("sound")?;
    let category: Option<SoundCategory> = reader.get("sound_category")?;
    let offset_sec: Option<f32> = reader.get("offset_sec")?;
    let preview_prefab: Option<PrefabPath> = reader.get("preview_prefab")?;
    let keys = reader.array("keys", read_key)?;

    if preview_prefab.is_some() && track_type != TrackType::Animation {
        return Err(reader.error(
            "preview_prefab",
            "only an Animation track has a preview_prefab",
        ));
    }
    if track_type == TrackType::Audio {
        let (Some(sound), None, true) = (sound, clip, keys.is_empty()) else {
            return Err(reader.error("type", "an Audio track has a sound and no clip or keys"));
        };
        let content = TrackContent::Audio {
            sound,
            category: category.unwrap_or(SoundCategory::Music),
            offset_sec: offset_sec.unwrap_or(0.0),
        };
        return Ok(SequenceTrack { name, content });
    }
    if sound.is_some() || category.is_some() || offset_sec.is_some() {
        return Err(reader.error("type", "only an Audio track has a sound"));
    }
    if name.is_none() {
        let expected = "names the entity it moves, as the player's bindings link it";
        return Err(reader.error("name", expected));
    }
    let content = match (track_type, clip) {
        (TrackType::Camera, None) if !keys.is_empty() => {
            check_keys(reader, &keys)?;
            TrackContent::CameraKeys(keys)
        }
        (TrackType::Camera, Some(clip)) if keys.is_empty() => TrackContent::CameraClip(clip),
        (TrackType::Camera, _) => {
            return Err(reader.error("type", "a Camera track has either clip or keys"));
        }
        (TrackType::Light, Some(clip)) if keys.is_empty() => TrackContent::Light(clip),
        (_, Some(clip)) if keys.is_empty() => TrackContent::Animation {
            clip,
            preview_prefab,
        },
        _ => {
            let name = track_type.name();
            return Err(reader.error("type", format!("a {name} track has a clip and no keys")));
        }
    };
    Ok(SequenceTrack { name, content })
}

fn read_key(reader: &JsonObjectReader) -> Result<CameraKey> {
    let time_sec: f32 = reader.required("time_sec")?;
    if time_sec < 0.0 {
        return Err(reader.error("time_sec", "must be a time from 0"));
    }
    let fov_y = reader.get("fov_y_deg")?.map(Degrees);
    if fov_y.is_some_and(|fov_y| fov_y.0 <= 0.0) {
        return Err(reader.error("fov_y_deg", "must be above 0"));
    }
    Ok(CameraKey {
        time_sec,
        pose: CameraPose {
            position: reader.required("position")?,
            rotation: quat_from_pitch_yaw_roll_deg(reader.get_or_default("rotation")?),
            fov_y,
        },
    })
}

fn check_keys(reader: &JsonObjectReader, keys: &[CameraKey]) -> Result<()> {
    for (index, pair) in keys.windows(2).enumerate() {
        if pair[1].time_sec < pair[0].time_sec {
            let index = index + 1;
            return Err(reader.error("keys", format!("[{index}]: keys go in time order")));
        }
    }
    for (index, group) in keys.windows(3).enumerate() {
        if group[0].time_sec == group[2].time_sec {
            let index = index + 2;
            let problem = format!("[{index}]: at most two keys (a cut) share a time");
            return Err(reader.error("keys", problem));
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
        position: from.position.lerp(to.position, alpha),
        rotation: from.rotation.slerp(to.rotation, alpha),
        fov_y: blended_fov
            .map(|(from, to)| from.lerp(to, alpha))
            .or(from.fov_y),
    })
}

pub fn key_cut_times(keys: &[CameraKey]) -> impl Iterator<Item = f32> + '_ {
    keys.windows(2)
        .filter(|pair| pair[0].time_sec == pair[1].time_sec)
        .map(|pair| pair[1].time_sec)
}
