//! Makes the scene that the renderer draws out of the world, and holds the components and tunings of how it looks.

mod camera;
mod color_lut;
mod decals_and_probes;
mod environment;
mod extractor;
mod far_lights;
mod frame;
mod ground_cover;
mod lights;
mod meshes;
mod motion_history;
mod particles;
mod post_process;
mod render_tuning;
mod skinned_meshes;
mod sky;
mod soft_ground;
mod terrain;
mod terrain_mesh;
mod toon;
mod viewer_camera;
mod water;

pub use camera::render_camera;
pub use color_lut::{ColorLutCache, parse_cube_lut};
pub use environment::{Fog, SkyAtmosphere, SkyColors};
pub use extractor::{FrameRequest, HistoryUse, RenderExtractor};
pub use far_lights::{FarLight, describe_far_light};
pub use ground_cover::{GroundUnderCover, place_ground_cover};
pub use meshes::apply_material;
pub use motion_history::MotionHistory;
pub use particles::{ParticleEngine, ParticleInstances};
pub use post_process::{
    AmbientOcclusionOverrides, BloomOverrides, ColorGradingOverrides, MotionBlurOverrides,
    PostProcess, PostProcessVolume, ScreenEffectOverrides,
};
pub use render_tuning::RenderTuning;
pub use terrain_mesh::{
    is_same_tile, make_terrain_material, make_terrain_tile, make_weights_texture,
};
pub use toon::Toon;
pub use viewer_camera::{FlightInput, FlightKeys, ViewerCamera};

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
    world.set_resource(ParticleInstances::default());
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
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::Animation,
            particles::particles_step,
        )
        .named("render_extract.particles_step")
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::FrameUpdate,
            particles::particles_frame,
        )
        .named("render_extract.particles_frame");
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::FrameUpdate,
            camera::camera_focus,
        )
        .named("render_extract.camera_focus");
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::Extract,
            extractor::place_view,
        )
        .named("render_extract.view")
        .before(plana_physics::systems::debug_draw);
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::Extract,
            extractor::extract,
        )
        .named("render_extract.extract")
        .after(plana_physics::systems::debug_draw);
}

fn take_graphics_settings(
    mut requests: Taker<GraphicsSettingsRequest>,
    mut settings: ResMut<GraphicsSettings>,
) {
    if let Some(request) = requests.take_last() {
        settings.quality = request.quality;
    }
}
