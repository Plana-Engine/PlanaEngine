use plana_core::asset_path::UiScreenPath;
use plana_world::world::params::Res;
use plana_world::world::{Message, TuningOwner, World};
use plana_world::{Reflect, Resource, ViewModel};

/// The scene has loaded, its first tick has run and the player sees it
///
/// It comes in the second tick in which time moves, whatever the loading took, so a replay and a headless run get it
/// in the same tick.
#[derive(Clone, Debug, Reflect)]
pub struct SceneReadyMessage {}
impl Message for SceneReadyMessage {}

/// How far the scene has loaded
///
/// No tick runs while a scene loads, so every system reads 1.
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct SceneLoading {
    /// 0 nothing, 1 everything
    #[field(default = 1.0, transient)]
    pub progress: f32,
}

/// What a loading screen shows
#[derive(Clone, Debug, Reflect, ViewModel)]
pub struct LoadingViewModel {
    /// 0 nothing, 1 everything
    pub progress: f32,
}
fn loading_view_model(loading: Res<SceneLoading>) -> LoadingViewModel {
    LoadingViewModel {
        progress: loading.progress,
    }
}

/// The UI screen shown while a scene loads
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "loading_screen")]
pub struct LoadingScreenParams {
    /// Shown over everything; empty keeps the last picture until the scene is ready
    #[field(default = Some(UiScreenPath::new("engine://ui/loading.ui.json")))]
    pub screen: Option<UiScreenPath>,
    /// A scene that is ready sooner shows no loading screen
    #[field(default = 0.3, range(0.0, 10.0))]
    pub show_after_sec: f32,
    /// Once shown, the screen stays at least this long, so it never flashes by
    #[field(default = 0.5, range(0.0, 10.0))]
    pub min_shown_sec: f32,
}

pub fn register_scene_loading_types(world: &mut World) {
    world.register_message::<SceneReadyMessage>();
    world.register_game_resource::<SceneLoading>();
    world.register_view_model(loading_view_model);
    world.register_tuning::<LoadingScreenParams>(TuningOwner::Game);
}
