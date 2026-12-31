//! What the player set in the options menu, kept in `save://settings.json`.

mod graphics;
mod sound;
mod upgrade;

pub use graphics::{GraphicsQuality, GraphicsSettings, GraphicsSettingsRequest};
pub use sound::{HeadphoneSound, SoundSettings, SoundSettingsRequest};

use plana_core::Reflect;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::read_object;
use plana_core::reflect::{FieldFilter, read_whole};
use plana_core::schema_upgrade::{
    SchemaUpgradeStep, current_schema_version, upgrade_schema_version,
};
use plana_input::player_keys::ControlSettings;
use upgrade::UPGRADE_STEPS;

/// A part that is not in the file is as the game has it.
fn read_part<T: Reflect + Default>(part: Option<&Json>) -> Result<T> {
    let read = part.map(|part| read_whole(part, FieldFilter::All));
    read.unwrap_or_else(|| Ok(T::default())).context("settings")
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Settings {
    pub graphics: GraphicsSettings,
    pub sound: SoundSettings,
    pub controls: ControlSettings,
}

impl Settings {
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
