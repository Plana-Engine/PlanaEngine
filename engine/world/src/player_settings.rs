//! What the player set in the options menu, kept in `save://settings.json`.

use crate::components::{RenderExtractKey, RuntimeKey};
use crate::input::player_keys::ControlSettings;
use crate::world::Request;
use crate::{NamedEnum, Reflect, Resource};
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::read_object;
use plana_core::reflect::{FieldFilter, read_whole};
use plana_core::schema_upgrade::{
    SchemaUpgradeStep, current_schema_version, upgrade_schema_version,
};

const UPGRADE_STEPS: &[SchemaUpgradeStep] = &[let_headphones_be_automatic];

/// They were only on or off.
fn let_headphones_be_automatic(root: &mut Json) -> Result<()> {
    let sound = root.get_mut("sound");
    let Some(headphones) = sound.and_then(|sound| sound.get_mut("headphones")) else {
        return Ok(());
    };
    let Some(is_on) = headphones.as_bool() else {
        bail!("sound.headphones: must be true or false");
    };
    *headphones = if is_on { "On" } else { "Off" }.into();
    Ok(())
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum GraphicsQuality {
    Low,
    Medium,
    #[default]
    High,
}

/// The player's graphics quality (save://settings.json); change it with GraphicsSettingsRequest
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(key = RenderExtractKey)]
pub struct GraphicsSettings {
    /// Low and Medium cap the costly render tuning values; High keeps them
    #[field(read_only)]
    pub quality: GraphicsQuality,
}

/// Sets the player's graphics quality; the runtime keeps it in save://settings.json
#[derive(Clone, Debug, Reflect)]
pub struct GraphicsSettingsRequest {
    /// Low, Medium or High
    pub quality: GraphicsQuality,
}
impl Request for GraphicsSettingsRequest {}

/// Whether sounds are placed all around the head, for headphones, or between the left and right speaker.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum HeadphoneSound {
    /// On when the computer says that its sound goes to headphones. It often calls headphones speakers.
    #[default]
    Automatic,
    On,
    Off,
}

/// The player's sound settings, volumes 0 silent to 1 as authored (save://settings.json); change them with
/// SoundSettingsRequest
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(key = RuntimeKey)]
pub struct SoundSettings {
    /// Everything
    #[field(default = 1.0, range(0.0, 1.0), read_only)]
    pub master_volume: f32,
    /// Music
    #[field(default = 1.0, range(0.0, 1.0), read_only)]
    pub music_volume: f32,
    /// Sound effects
    #[field(default = 1.0, range(0.0, 1.0), read_only)]
    pub effects_volume: f32,
    /// Sounds of places
    #[field(default = 1.0, range(0.0, 1.0), read_only)]
    pub ambience_volume: f32,
    /// Menu sounds
    #[field(default = 1.0, range(0.0, 1.0), read_only)]
    pub ui_volume: f32,
    /// On places sounds all around the head, Off between the left and right speaker; Automatic does what fits the
    /// sound device
    #[field(read_only)]
    pub headphones: HeadphoneSound,
}

/// Sets the player's sound settings it names, volumes 0 silent to 1 as authored, and keeps the others; the runtime
/// keeps them in save://settings.json
#[derive(Clone, Debug, Reflect)]
pub struct SoundSettingsRequest {
    /// Everything
    #[field(range(0.0, 1.0))]
    pub master_volume: Option<f32>,
    /// Music
    #[field(range(0.0, 1.0))]
    pub music_volume: Option<f32>,
    /// Sound effects
    #[field(range(0.0, 1.0))]
    pub effects_volume: Option<f32>,
    /// Sounds of places
    #[field(range(0.0, 1.0))]
    pub ambience_volume: Option<f32>,
    /// Menu sounds
    #[field(range(0.0, 1.0))]
    pub ui_volume: Option<f32>,
    /// On places sounds all around the head, Off between the left and right speaker; Automatic does what fits the
    /// sound device
    pub headphones: Option<HeadphoneSound>,
}
impl Request for SoundSettingsRequest {}

/// A part that is not in the file is as the game has it.
fn read_part<T: Reflect + Default>(part: Option<&Json>) -> Result<T> {
    let read = part.map(|part| read_whole(part, FieldFilter::All));
    read.unwrap_or_else(|| Ok(T::default())).context("settings")
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct PlayerSettings {
    pub graphics: GraphicsSettings,
    pub sound: SoundSettings,
    pub controls: ControlSettings,
}

impl PlayerSettings {
    pub fn to_json(&self) -> Json {
        let mut root = json_object! {
            "schema_version": current_schema_version(UPGRADE_STEPS),
            "graphics": self.graphics.to_json(FieldFilter::All),
        };
        let defaults = SoundSettings::default().to_json(FieldFilter::All);
        let mut sound = self.sound.to_json(FieldFilter::All);
        sound
            .members_mut()
            .retain(|key, value| defaults.get(key) != Some(value));
        if !sound.is_empty() {
            root.set("sound", sound);
        }
        if !self.controls.chosen.is_empty() {
            root.set("controls", self.controls.to_json(FieldFilter::All));
        }
        root
    }

    pub fn from_json(root: Json) -> Result<Self> {
        Self::from_json_upgrading(root, UPGRADE_STEPS)
    }
    pub fn from_json_upgrading(mut root: Json, steps: &[SchemaUpgradeStep]) -> Result<Self> {
        upgrade_schema_version(&mut root, steps).context("settings")?;
        let (graphics, sound, controls) = read_object(&root, "settings", |reader| {
            reader.skip("schema_version");
            let graphics = reader.find("graphics");
            let graphics = graphics.ok_or_else(|| reader.error("graphics", "is required"))?;
            Ok((graphics, reader.find("sound"), reader.find("controls")))
        })?;
        Ok(Self {
            graphics: read_whole(graphics, FieldFilter::All).context("settings")?,
            sound: read_part(sound)?,
            controls: read_part(controls)?,
        })
    }
}
