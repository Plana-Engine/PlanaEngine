//! A settings screen: sliders, checkboxes, a dropdown and a name, and a stamp once they are saved. Only the graphics
//! quality is real; the engine keeps it.

use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions, UiOption};
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings, GraphicsSettingsRequest};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut, Sender};
use plana_world::{Component, Reflect, Resource, ViewModel};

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

/// UI showcase: what the player filled into the settings form
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct FilledSettings {
    #[field(transient, read_only)]
    pub started: bool,
    /// 0 to 100
    #[field(transient, read_only)]
    pub music: f32,
    /// 0 to 100
    #[field(transient, read_only)]
    pub effects: f32,
    #[field(transient, read_only)]
    pub subtitles: bool,
    #[field(transient, read_only)]
    pub invert_look: bool,
    #[field(transient, read_only)]
    pub player_name: String,
    /// Nothing changed since it was saved
    #[field(transient, read_only)]
    pub saved: bool,
    #[field(transient, read_only)]
    pub saves: u32,
}

impl FilledSettings {
    fn reset(&mut self, start: &SettingsForm) {
        self.music = start.music;
        self.effects = start.effects;
        self.subtitles = start.subtitles;
        self.invert_look = start.invert_look;
        self.player_name = start.player_name.text().into();
    }
}

/// What the player does on the settings screen.
#[derive(Clone, Debug, UiActions)]
pub enum SettingsAction {
    SetMusic(f32),
    SetEffects(f32),
    SetSubtitles(bool),
    SetInvertLook(bool),
    SetQuality(UiOption),
    SetName(String),
    Save,
    Reset,
}

fn fill_settings(
    actions: Actions<SettingsAction>,
    starts: Query<&SettingsForm>,
    mut form: ResMut<FilledSettings>,
    mut qualities: Sender<GraphicsSettingsRequest>,
) {
    let Some(start) = starts.first() else {
        return;
    };
    if !form.started {
        form.reset(start);
        form.started = true;
    }
    for action in actions.iter() {
        form.saved = false;
        match action {
            SettingsAction::SetMusic(music) => form.music = music,
            SettingsAction::SetEffects(effects) => form.effects = effects,
            SettingsAction::SetSubtitles(subtitles) => form.subtitles = subtitles,
            SettingsAction::SetInvertLook(invert_look) => form.invert_look = invert_look,
            SettingsAction::SetName(name) => form.player_name = name,
            SettingsAction::SetQuality(UiOption(row)) => {
                if let Some(&quality) = QUALITY_OF_ROW.get(row as usize) {
                    qualities.send(GraphicsSettingsRequest { quality });
                }
            }
            SettingsAction::Save => {
                form.saved = true;
                form.saves += 1;
            }
            SettingsAction::Reset => form.reset(start),
        }
    }
}

/// UI showcase: the settings form as its screen shows it
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct SettingsViewModel {
    /// 0 to 100
    pub music: f32,
    /// 0 to 100
    pub effects: f32,
    pub music_text: String,
    pub effects_text: String,
    pub subtitles: bool,
    pub invert_look: bool,
    /// Row of the dropdown: high, medium, low
    pub graphics_quality: u32,
    pub player_name: String,
    pub stamped: bool,
    pub stamp_plays: u32,
}

fn row_of(quality: GraphicsQuality) -> u32 {
    let row = QUALITY_OF_ROW.iter().position(|&known| known == quality);
    row.unwrap_or(0) as u32
}

fn view_settings(form: Res<FilledSettings>, settings: Res<GraphicsSettings>) -> SettingsViewModel {
    SettingsViewModel {
        music: form.music,
        effects: form.effects,
        music_text: format!("{:.0}", form.music),
        effects_text: format!("{:.0}", form.effects),
        subtitles: form.subtitles,
        invert_look: form.invert_look,
        graphics_quality: row_of(settings.quality),
        player_name: form.player_name.clone(),
        stamped: form.saved,
        stamp_plays: form.saves,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<SettingsForm>();
    types.resource::<FilledSettings>();
    types.ui_actions::<SettingsAction>();
    types.view_model(view_settings);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, fill_settings);
}
