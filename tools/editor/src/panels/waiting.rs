//! What the shell's screen names of panels that are not ported yet. Whoever ports one takes its names out of here.

use plana_world::world::World;
use plana_world::{Reflect, Resource};

/// What the Changes page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct EditorChanges {
    tab: String,
}

pub(crate) fn register_views(views: &mut World) {
    views.register_game_resource::<EditorChanges>();
}
