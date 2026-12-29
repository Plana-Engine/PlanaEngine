//! The Model of the settings screen: the values that it starts with. Only the graphics
//! quality is real; the engine keeps it.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::{Component, Reflect};

/// UI showcase: what the settings form starts with
#[derive(Clone, Debug, Reflect, Component)]
pub struct SettingsForm {
    pub music: f32,
    pub effects: f32,
    pub subtitles: bool,
    pub invert_look: bool,
    pub player_name: StringId,
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<SettingsForm>();
}
