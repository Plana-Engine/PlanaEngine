use plana_core::asset_path::SoundPath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::NamedEnum;
use plana_platform::json_library::{JsonDocument, JsonLibrary};

use crate::spatial::{MIN_ATTENUATION_DISTANCE_M, SpatialAttenuation};

const SCHEMA_VERSION: i32 = 1;

/// What the player's volume settings turn up and down apart.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
#[repr(u8)]
pub enum SoundCategory {
    #[default]
    Effects,
    Music,
    Ambience,
    Ui,
}

/// Which sound stays when more want to play than the limits allow.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
#[repr(u8)]
pub enum SoundPriority {
    Low,
    #[default]
    Normal,
    High,
}

/// One kind of sound: the files it picks from, and how it is heard.
#[derive(Clone, Debug)]
pub struct SoundCue {
    pub sounds: Vec<SoundPath>,
    pub category: SoundCategory,
    pub priority: SoundPriority,
    /// How many plays of this cue are heard at once.
    pub max_voices: u32,
    pub volume_db: f32,
    pub volume_variation_db: f32,
    pub attenuation: SpatialAttenuation,
    pub occluded_volume_db: f32,
    pub occluded_low_pass_hz: f32,
}

pub type SoundCueLibrary = JsonLibrary<SoundCue>;

impl SoundCue {
    pub fn new(sounds: Vec<SoundPath>) -> Self {
        Self {
            sounds,
            category: SoundCategory::default(),
            priority: SoundPriority::default(),
            max_voices: 8,
            volume_db: 0.0,
            volume_variation_db: 0.0,
            attenuation: SpatialAttenuation::default(),
            occluded_volume_db: -12.0,
            occluded_low_pass_hz: 1000.0,
        }
    }

    /// The sound and the volume in decibels of one play; `draw` is a random number.
    pub fn choose_play(&self, draw: u32) -> (&SoundPath, f32) {
        let index = (draw & 0xFFFF) as usize % self.sounds.len();
        let volume_fraction = (draw >> 16) as f32 / f32::from(u16::MAX);
        let volume_db = self.volume_db - volume_fraction * self.volume_variation_db;
        (&self.sounds[index], volume_db)
    }
}

fn at_least(reader: &JsonObjectReader, key: &str, minimum: f32, default: f32) -> Result<f32> {
    let value = reader.get_or(key, default)?;
    if value < minimum {
        return Err(reader.error(key, format!("expected a number of at least {minimum}")));
    }
    Ok(value)
}

impl JsonDocument for SoundCue {
    const NAME: &str = "Sound cue";

    fn parse(root: &Json, path: &str) -> Result<Self> {
        read_object(root, path, |reader| {
            if reader.required::<i32>("SchemaVersion")? != SCHEMA_VERSION {
                bail!("{path}.SchemaVersion: expected {SCHEMA_VERSION}");
            }
            let defaults = Self::new(reader.required("Sounds")?);
            if defaults.sounds.is_empty() {
                bail!("{path}.Sounds: expected a list of at least one sound file");
            }
            let distances = defaults.attenuation;
            let cue = Self {
                category: reader.get_or("Category", defaults.category)?,
                priority: reader.get_or("Priority", defaults.priority)?,
                max_voices: reader.get_or("MaxVoices", defaults.max_voices)?,
                volume_db: reader.get_or("VolumeDb", defaults.volume_db)?,
                volume_variation_db: at_least(reader, "VolumeVariationDb", 0.0, 0.0)?,
                attenuation: SpatialAttenuation {
                    min_distance_m: at_least(
                        reader,
                        "MinDistanceM",
                        MIN_ATTENUATION_DISTANCE_M,
                        distances.min_distance_m,
                    )?,
                    max_distance_m: at_least(
                        reader,
                        "MaxDistanceM",
                        MIN_ATTENUATION_DISTANCE_M,
                        distances.max_distance_m,
                    )?,
                },
                occluded_volume_db: reader
                    .get_or("OccludedVolumeDb", defaults.occluded_volume_db)?,
                occluded_low_pass_hz: at_least(
                    reader,
                    "OccludedLowPassHz",
                    20.0,
                    defaults.occluded_low_pass_hz,
                )?,
                sounds: defaults.sounds,
            };
            if cue.max_voices == 0 {
                bail!("{path}.MaxVoices: expected at least 1");
            }
            if cue.attenuation.max_distance_m <= cue.attenuation.min_distance_m {
                bail!("{path}.MaxDistanceM: expected more than MinDistanceM");
            }
            Ok(cue)
        })
    }

    fn inspect(&self, out: &mut Json) {
        let sounds: Vec<Json> = self
            .sounds
            .iter()
            .map(|sound| sound.as_str().into())
            .collect();
        out.set("Sounds", sounds);
        out.set("Category", self.category.name());
        out.set("Priority", self.priority.name());
        out.set("MaxVoices", self.max_voices);
    }
}
