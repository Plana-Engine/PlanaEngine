//! What the shell's screen names of panels that are not ported yet. Whoever ports one takes its names out of here.

use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::shortcuts::ShortcutCommand as Command;

/// What the Changes page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct EditorChanges {
    tab: String,
}

pub(crate) fn register_views(views: &mut World) {
    views.register_game_resource::<EditorChanges>();
}

pub(crate) const ACTIONS: &[&str] = &["editor.drop_prefab"];

pub(crate) const COMMANDS: &[Command] = &[Command::CaptureViewport, Command::ToggleRecording];
