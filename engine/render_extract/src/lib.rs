//! Makes the scene that the renderer draws out of the world, and holds the components and tunings of how it looks.

mod color_lut;
mod environment;
mod post_process;
mod render_tuning;
mod toon;

pub use color_lut::{ColorLutCache, parse_cube_lut};
pub use environment::{Fog, SkyAtmosphere, SkyColors};
pub use post_process::{
    AmbientOcclusionOverrides, BloomOverrides, ColorGradingOverrides, MotionBlurOverrides,
    PostProcess, PostProcessVolume, ScreenEffectOverrides,
};
pub use render_tuning::RenderTuning;
pub use toon::Toon;

use plana_world::components::RENDER_EXTRACT_WRITE;
use plana_world::player_settings::{GraphicsSettings, GraphicsSettingsRequest};
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::{ResMut, Taker};
use plana_world::world::{TuningOwner, World};

pub fn register_types(world: &mut World) {
    world.register_tuning::<RenderTuning>(TuningOwner::Game);
    world.register::<PostProcess>();
    world.register::<PostProcessVolume>();
    world.register::<Fog>();
    world.register::<SkyAtmosphere>();
    world.register::<SkyColors>();
    world.register::<Toon>();
    world.set_resource(GraphicsSettings::default());
    world.register_request::<GraphicsSettingsRequest>();
}

pub fn add_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::StateTransition,
            take_graphics_settings,
        )
        .named("render_extract.graphics_settings")
        .in_pause(WhilePaused::RunsInAnyPause);
}

fn take_graphics_settings(
    mut requests: Taker<GraphicsSettingsRequest>,
    mut settings: ResMut<GraphicsSettings>,
) {
    if let Some(request) = requests.take_last() {
        settings.quality = request.quality;
    }
}
