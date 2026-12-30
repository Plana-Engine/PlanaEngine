//! `<name>.plana`, the file that makes a folder a game.

use std::path::Path;

use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::pacing::DEFAULT_TICK_HZ;
use plana_core::reader::read_object;
use plana_platform::disk::{path_text, read_file};
use plana_platform::known_games::find_project_file;
use plana_runtime::config::UiConfig;

const SCHEMA_VERSION: i32 = 1;
/// In errors.
const PROJECT: &str = "the .plana file";

#[derive(Clone, Debug)]
pub struct GameProject {
    /// That of its crate, when it has code of its own.
    pub name: String,
    pub display_name: String,
    /// For the launcher.
    pub description: String,
    pub default_scene: String,
    pub tick_hz: u32,
    pub languages: Vec<String>,
    pub default_language: String,
    pub ui_reference_width_pixels: u32,
    pub ui_reference_height_pixels: u32,
}

impl GameProject {
    pub fn parse(text: &str) -> Result<Self> {
        let root = Json::parse(text.as_bytes()).context(PROJECT)?;
        let ui = UiConfig::default();
        let project = read_object(&root, PROJECT, |project| {
            let schema: i32 = project.required("schema_version")?;
            if schema != SCHEMA_VERSION {
                let problem = format!("is {schema}, this engine reads {SCHEMA_VERSION}");
                return Err(project.error("schema_version", problem));
            }
            // `plana` converts what is older before it opens the game.
            project.skip("content_version");
            let languages: Vec<String> = project.required("languages")?;
            let default_language: String = project.required("default_language")?;
            if !languages.contains(&default_language) {
                let problem = format!("'{default_language}' is not in 'languages'");
                return Err(project.error("default_language", problem));
            }
            Ok(Self {
                name: project.required("name")?,
                display_name: project.required("display_name")?,
                description: project.get_or_default("description")?,
                default_scene: project.required("default_scene")?,
                tick_hz: project.get_or("fixed_tick_hz", DEFAULT_TICK_HZ)?,
                languages,
                default_language,
                ui_reference_width_pixels: project
                    .get_or("ui_reference_width_pixels", ui.reference_width_pixels)?,
                ui_reference_height_pixels: project
                    .get_or("ui_reference_height_pixels", ui.reference_height_pixels)?,
            })
        })?;
        Ok(project)
    }

    /// Reads the project of the game in this folder.
    pub fn read(game_folder: &Path) -> Result<Self> {
        let file = find_project_file(game_folder)?;
        let text = String::from_utf8(read_file(&file)?)
            .map_err(|error| Error::invalid(error.to_string()))
            .context(path_text(&file))?;
        Self::parse(&text).context(path_text(game_folder))
    }
}
