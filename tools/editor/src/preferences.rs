//! One person's own Editor settings. They are in the person's application data, never in a project.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::reader::read_object;
use plana_platform::disk::{path_text, read_json_file, write_file_atomic};
use plana_platform::file_system::user_data_folder;

use crate::keymap::Keymap;

#[derive(Clone, Debug, PartialEq)]
pub struct Preferences {
    pub keys: Keymap,
    /// The system's without one.
    pub language: Option<String>,
    /// How long an engine that an agent started for itself goes on without a tool call; forever without a value.
    /// scripts/dev/plana_mcp.py reads it from the file.
    pub idle_engine_exit_minutes: Option<u32>,
}

const FIRST_IDLE_MINUTES: Option<u32> = Some(15);

impl Default for Preferences {
    fn default() -> Self {
        Self {
            keys: Keymap::default(),
            language: None,
            idle_engine_exit_minutes: FIRST_IDLE_MINUTES,
        }
    }
}

pub fn default_preferences_file() -> Option<PathBuf> {
    Some(user_data_folder("plana")?.join("editor_preferences.json"))
}

impl Preferences {
    /// Those a person starts with when there is no such file.
    pub fn read(file: &Path) -> Result<Self> {
        if !file.exists() {
            return Ok(Self::default());
        }
        let path = path_text(file);
        let written = read_json_file(file)?;
        read_object(&written, path, |saved| {
            let keys = saved.find("shortcuts").filter(|keys| keys.is_object());
            let minutes = match saved.find("idle_engine_exit_minutes") {
                Some(Json::Null) => None,
                Some(minutes) => minutes
                    .as_u32()
                    .filter(|minutes| *minutes > 0)
                    .or(FIRST_IDLE_MINUTES),
                None => FIRST_IDLE_MINUTES,
            };
            Ok(Self {
                keys: keys.map(Keymap::from_json).unwrap_or_default(),
                language: saved
                    .get::<String>("language")?
                    .filter(|language| !language.is_empty()),
                idle_engine_exit_minutes: minutes,
            })
        })
    }

    pub fn write(&self, file: &Path) -> Result<()> {
        let mut saved = Json::object();
        saved.set("shortcuts", self.keys.to_json());
        if let Some(language) = &self.language {
            saved.set("language", language.as_str());
        }
        if self.idle_engine_exit_minutes != FIRST_IDLE_MINUTES {
            let minutes = self.idle_engine_exit_minutes.map_or(Json::Null, Json::from);
            saved.set("idle_engine_exit_minutes", minutes);
        }
        write_json(file, &saved)
    }
}

/// Makes the folder of the file too.
pub(crate) fn write_json(file: &Path, value: &Json) -> Result<()> {
    if let Some(folder) = file.parent() {
        std::fs::create_dir_all(folder).map_err(|error| {
            let message = format!("cannot make '{}': {error}", path_text(folder));
            Error::new(ErrorCode::IoFailed, message)
        })?;
    }
    write_file_atomic(file, value.to_canonical_text().as_bytes())
}
