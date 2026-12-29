//! The files that belong to the player of this machine: who they are, and their settings.

use log::{error, warn};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_world::input::player_keys::ControlSettings;
use plana_world::player_settings::{GraphicsSettings, PlayerSettings, SoundSettings};

use super::Runtime;

const SETTINGS_PATH: &str = "save://settings.json";
const PROFILE_PATH: &str = "save://player_profile.json";

impl Runtime {
    /// Who owns this machine; made up the first time.
    pub(super) fn read_or_make_player_profile(&self) -> PersonId {
        if self.files.exists(PROFILE_PATH) {
            let problem = match self.files.read_json(PROFILE_PATH) {
                Ok(profile) => match PersonId::parse(profile.str_or("person", "")) {
                    Some(person) => return person,
                    None => format!("'{PROFILE_PATH}' names no person"),
                },
                Err(error) => error.message,
            };
            warn!("This machine's player gets a new id: {problem}");
        }
        let person = PersonId(Uuid::new_random());
        let profile = json_object! { "person": person.to_string() };
        self.write_player_file(PROFILE_PATH, &profile);
        person
    }

    fn write_player_file(&self, path: &str, root: &Json) {
        if let Err(error) = self.files.write(path, &root.to_canonical_text()) {
            error!("Writing '{path}' failed: {}", error.message);
        }
    }

    pub(super) fn load_player_settings(&mut self) {
        if !self.files.exists(SETTINGS_PATH) {
            return;
        }
        let read = self.files.read_json(SETTINGS_PATH);
        match read.and_then(PlayerSettings::from_json) {
            Ok(settings) => {
                self.settings_in_file = settings;
                self.put_settings_of_file();
            }
            Err(error) => warn!(
                "player settings '{SETTINGS_PATH}': {}; using the defaults",
                error.message
            ),
        }
    }

    pub(super) fn put_settings_of_file(&mut self) {
        self.world
            .set_resource(self.settings_in_file.graphics.clone());
        self.world.set_resource(self.settings_in_file.sound.clone());
        self.world
            .set_resource(self.settings_in_file.controls.clone());
    }

    pub(super) fn write_player_settings_if_changed(&mut self) {
        let world = &self.world;
        let (Some(graphics), Some(sound), Some(controls)) = (
            world.resource::<GraphicsSettings>(),
            world.resource::<SoundSettings>(),
            world.resource::<ControlSettings>(),
        ) else {
            return;
        };
        let chosen = PlayerSettings {
            graphics: graphics.clone(),
            sound: sound.clone(),
            controls: controls.clone(),
        };
        if chosen == self.settings_in_file {
            return;
        }
        if self.replay.running().is_some() {
            // The settings are the player's choice, not part of the play that a replay or rewind repeats.
            self.put_settings_of_file();
            return;
        }
        self.write_player_file(SETTINGS_PATH, &chosen.to_json());
        self.settings_in_file = chosen;
    }
}
