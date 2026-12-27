//! How a person left the Editor, which the next start brings back.

use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use log::warn;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::read_json_file;
use plana_platform::platform::WindowPlacement;

use crate::preferences::write_json;

#[derive(Clone, Debug, PartialEq)]
pub struct Layout {
    /// Of the panels that a splitter resized, by their names in the screens.
    pub panel_sizes: BTreeMap<String, f32>,
    pub selected_tabs: BTreeMap<String, String>,
    pub bottom_panel_shown: bool,
    pub engine_content_shown: bool,
    /// The sections of Details that are not as they start.
    pub flipped_sections: BTreeSet<String>,
    /// By game, the newest first.
    pub recent_scenes: BTreeMap<String, Vec<String>>,
    pub window: Option<WindowPlacement>,
}

impl Default for Layout {
    fn default() -> Self {
        Self {
            panel_sizes: BTreeMap::new(),
            selected_tabs: BTreeMap::new(),
            bottom_panel_shown: true,
            engine_content_shown: false,
            flipped_sections: BTreeSet::new(),
            recent_scenes: BTreeMap::new(),
            window: None,
        }
    }
}

fn read_texts<T: FromIterator<String>>(array: &Json) -> T {
    let texts = array.elements().iter().filter_map(Json::as_str);
    texts.map(str::to_owned).collect()
}

fn texts_to_json<'a>(texts: impl IntoIterator<Item = &'a String>) -> Json {
    let texts = texts.into_iter().map(|text| Json::from(text.as_str()));
    Json::Array(texts.collect())
}

fn read_window(written: &Json) -> Option<WindowPlacement> {
    let number = |key| written.get(key).as_i32();
    let length = |key| number(key).filter(|length| *length > 0);
    Some(WindowPlacement {
        x: number("X")?,
        y: number("Y")?,
        width: length("Width")?,
        height: length("Height")?,
        maximized: written.get("Maximized").as_bool() == Some(true),
    })
}

impl Layout {
    pub fn flip_section(&mut self, section: &str) {
        if !self.flipped_sections.remove(section) {
            self.flipped_sections.insert(section.to_owned());
        }
    }

    pub fn add_recent_scene(&mut self, game: &str, scene: &str) {
        const MOST: usize = 8;
        let scenes = self.recent_scenes.entry(game.to_owned()).or_default();
        scenes.retain(|recent| recent != scene);
        scenes.insert(0, scene.to_owned());
        scenes.truncate(MOST);
    }

    /// The layout a person starts with when the file is missing or broken: losing the file loses only this.
    pub fn read(file: &Path) -> Self {
        if !file.exists() {
            return Self::default();
        }
        match read_json_file(file) {
            Ok(written) => Self::from_json(&written),
            Err(error) => {
                warn!("Editor layout is not read: {}", error.message);
                Self::default()
            }
        }
    }

    pub fn write(&self, file: &Path) -> Result<()> {
        write_json(file, &self.to_json())
    }

    fn from_json(written: &Json) -> Self {
        let sizes = written.get("PanelSizes").members().iter();
        let tabs = written.get("SelectedTabs").members().iter();
        let recent = written.get("RecentScenes").members().iter();
        let is_on = |key, usual| written.get(key).as_bool().unwrap_or(usual);
        Self {
            panel_sizes: sizes
                .filter_map(|(name, size)| Some((name.clone(), size.as_f32()?)))
                .filter(|(_, size)| *size > 0.0)
                .collect(),
            selected_tabs: tabs
                .filter_map(|(name, tab)| Some((name.clone(), tab.as_str()?.to_owned())))
                .collect(),
            bottom_panel_shown: is_on("BottomPanelShown", true),
            engine_content_shown: is_on("EngineContentShown", false),
            flipped_sections: read_texts(written.get("FlippedSections")),
            recent_scenes: recent
                .map(|(game, scenes)| (game.clone(), read_texts(scenes)))
                .collect(),
            window: read_window(written.get("Window")),
        }
    }

    fn to_json(&self) -> Json {
        let mut written = json_object! {
            "PanelSizes": Json::object(),
            "SelectedTabs": Json::object(),
            "BottomPanelShown": self.bottom_panel_shown,
            "EngineContentShown": self.engine_content_shown,
            "FlippedSections": texts_to_json(&self.flipped_sections),
            "RecentScenes": Json::object(),
        };
        for (name, size) in &self.panel_sizes {
            written.entry("PanelSizes").set(name, *size);
        }
        for (name, tab) in &self.selected_tabs {
            written.entry("SelectedTabs").set(name, tab.as_str());
        }
        for (game, scenes) in &self.recent_scenes {
            written
                .entry("RecentScenes")
                .set(game, texts_to_json(scenes));
        }
        if let Some(window) = &self.window {
            let placement = json_object! {
                "X": window.x,
                "Y": window.y,
                "Width": window.width,
                "Height": window.height,
                "Maximized": window.maximized,
            };
            written.set("Window", placement);
        }
        written
    }
}
