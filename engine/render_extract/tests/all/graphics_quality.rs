use plana_render::settings::{GiSettings, ScreenReflectionQuality, ScreenReflectionSettings};
use plana_render_extract::RenderTuning;
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings, GraphicsSettingsRequest};
use plana_world::system::SystemStage;
use plana_world::world::World;

use crate::stage::Stage;

#[test]
fn high_keeps_the_developers_values_and_the_others_cap_the_costly_ones() {
    let developer = RenderTuning {
        sun_shadow_map_resolution: 4096,
        screen_reflection: ScreenReflectionSettings {
            quality: ScreenReflectionQuality::High,
            ..ScreenReflectionSettings::default()
        },
        ..RenderTuning::default()
    };
    assert_eq!(developer.at_quality(GraphicsQuality::High), developer);

    let medium = developer.at_quality(GraphicsQuality::Medium);
    assert!(medium.ray_traced_shadows);
    assert_eq!(medium.sun_shadow_map_resolution, 2048);
    assert_eq!(medium.local_shadow_max_lights, 4);
    assert_eq!(medium.local_shadow_atlas_resolution, 2048);
    assert_eq!(medium.mesh_lod_distance_scale, 0.75);
    assert_eq!(
        medium.screen_reflection.quality,
        ScreenReflectionQuality::Low
    );
    assert_eq!(medium.gi.probes_per_frame, 1024);

    let low = developer.at_quality(GraphicsQuality::Low);
    assert!(!low.ray_traced_shadows);
    assert_eq!(low.sun_shadow_map_resolution, 1024);
    assert_eq!(low.local_shadow_max_lights, 2);
    assert_eq!(low.local_shadow_atlas_resolution, 1024);
    assert_eq!(low.mesh_lod_distance_scale, 0.5);
    assert_eq!(low.screen_reflection.quality, ScreenReflectionQuality::Off);
    assert_eq!(low.gi.probes_per_frame, 512);
    assert_eq!(low.tone_mapper, developer.tone_mapper);
}

#[test]
fn a_quality_never_raises_a_value() {
    let modest = RenderTuning {
        ray_traced_shadows: false,
        sun_shadow_map_resolution: 512,
        local_shadow_max_lights: 1,
        local_shadow_atlas_resolution: 512,
        mesh_lod_distance_scale: 0.25,
        gi: GiSettings {
            probes_per_frame: 128,
            ..GiSettings::default()
        },
        ..RenderTuning::default()
    };
    assert_eq!(modest.at_quality(GraphicsQuality::Low), modest);
    assert_eq!(modest.at_quality(GraphicsQuality::Medium), modest);
}

#[test]
fn the_last_request_sets_the_quality() {
    let mut stage = Stage::new();
    let quality = |world: &World| world.resource::<GraphicsSettings>().unwrap().quality;
    assert_eq!(quality(&stage.world), GraphicsQuality::High);

    for quality in [GraphicsQuality::Medium, GraphicsQuality::Low] {
        stage
            .world
            .send_request(GraphicsSettingsRequest { quality });
    }
    stage.run(&[SystemStage::StateTransition]);
    assert_eq!(quality(&stage.world), GraphicsQuality::Low);
}
