//! A settings screen: sliders, checkboxes, a dropdown and a name, and a stamp once they are saved. Only the graphics
//! quality is real; the engine keeps it.

use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings, GraphicsSettingsRequest};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::{Component, Reflect};

const SET_MUSIC: &str = "ui_showcase.set_music";
const SET_EFFECTS: &str = "ui_showcase.set_effects";
const SET_SUBTITLES: &str = "ui_showcase.set_subtitles";
const SET_INVERT_LOOK: &str = "ui_showcase.set_invert_look";
const SET_QUALITY: &str = "ui_showcase.set_quality";
const SET_NAME: &str = "ui_showcase.set_name";
const SAVE_SETTINGS: &str = "ui_showcase.save_settings";
const RESET_SETTINGS: &str = "ui_showcase.reset_settings";

const QUALITY_OF_ROW: [GraphicsQuality; 3] = [
    GraphicsQuality::High,
    GraphicsQuality::Medium,
    GraphicsQuality::Low,
];

/// UI showcase: what the settings form starts with
#[derive(Clone, Debug, Reflect, Component)]
pub struct SettingsForm {
    pub music: f32,
    pub effects: f32,
    pub subtitles: bool,
    pub invert_look: bool,
    pub player_name: StringId,
}

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

    /// UI showcase: the values of the settings form
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct SettingsForm {
        #[field(transient, read_only)]
        pub started: bool,
        /// 0 to 100
        #[field(transient, read_only)]
        pub music: f32,
        /// 0 to 100
        #[field(transient, read_only)]
        pub effects: f32,
        #[field(transient, read_only)]
        pub music_text: String,
        #[field(transient, read_only)]
        pub effects_text: String,
        #[field(transient, read_only)]
        pub subtitles: bool,
        #[field(transient, read_only)]
        pub invert_look: bool,
        /// Row of the dropdown: high, medium, low
        #[field(transient, read_only)]
        pub graphics_quality: u32,
        #[field(transient, read_only)]
        pub player_name: String,
        #[field(transient, read_only)]
        pub stamped: bool,
        #[field(transient, read_only)]
        pub stamp_plays: u32,
    }
}

impl shown::SettingsForm {
    fn reset(&mut self, start: &SettingsForm) {
        self.music = start.music;
        self.effects = start.effects;
        self.subtitles = start.subtitles;
        self.invert_look = start.invert_look;
        self.player_name = start.player_name.text().into();
    }
}

fn update_settings(
    actions: Messages<UiActionMessage>,
    settings: Res<GraphicsSettings>,
    starts: Query<&SettingsForm>,
    mut form: ResMut<shown::SettingsForm>,
    mut qualities: Sender<GraphicsSettingsRequest>,
) {
    let start = starts.first();
    if let Some(start) = start
        && !form.started
    {
        form.reset(start);
        form.started = true;
    }
    for message in actions.iter() {
        let value = message.value;
        match message.action.text() {
            SAVE_SETTINGS => {
                form.stamped = true;
                form.stamp_plays += 1;
                continue;
            }
            RESET_SETTINGS => {
                let Some(start) = start else { continue };
                form.reset(start);
            }
            SET_MUSIC => {
                let UiControlValue::Slider(music) = value else {
                    continue;
                };
                form.music = music;
            }
            SET_EFFECTS => {
                let UiControlValue::Slider(effects) = value else {
                    continue;
                };
                form.effects = effects;
            }
            SET_SUBTITLES => {
                let UiControlValue::Checked(subtitles) = value else {
                    continue;
                };
                form.subtitles = subtitles;
            }
            SET_INVERT_LOOK => {
                let UiControlValue::Checked(invert_look) = value else {
                    continue;
                };
                form.invert_look = invert_look;
            }
            SET_NAME => form.player_name.clone_from(&message.text),
            SET_QUALITY => {
                let UiControlValue::Option(row) = value else {
                    continue;
                };
                let Some(&quality) = QUALITY_OF_ROW.get(row as usize) else {
                    continue;
                };
                qualities.send(GraphicsSettingsRequest { quality });
            }
            _ => continue,
        }
        form.stamped = false;
    }
    form.music_text = format!("{:.0}", form.music);
    form.effects_text = format!("{:.0}", form.effects);
    form.graphics_quality = match settings.quality {
        GraphicsQuality::High => 0,
        GraphicsQuality::Medium => 1,
        GraphicsQuality::Low => 2,
    };
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<SettingsForm>();
    types.resource::<shown::SettingsForm>();
    for action in [
        SET_MUSIC,
        SET_EFFECTS,
        SET_SUBTITLES,
        SET_INVERT_LOOK,
        SET_QUALITY,
        SET_NAME,
        SAVE_SETTINGS,
        RESET_SETTINGS,
    ] {
        types.ui_action(action);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, update_settings);
}
