//! How much memory of the graphics card pictures take.

use plana_asset::asset_manager::AssetManager;
use plana_core::math::Vec3;
use plana_render::scene::RenderScene;
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};
use plana_render::{Picture, Renderer};

use crate::pictures::{assert_no_complaints, engine_assets, open_renderer, sunlit_shapes};

/// No other test draws in this size, so its images are new.
const SIZE: (u32, u32) = (1000, 500);
const PIXELS: u64 = 500_000;

fn draw(renderer: &mut Renderer, assets: &AssetManager, scene: &RenderScene) -> (Picture, u64) {
    renderer.forget_last_frame();
    for _ in 0..3 {
        renderer.draw(scene, assets, SIZE).unwrap();
    }
    assert_no_complaints();
    let picture = renderer.read_picture().unwrap();
    (picture, renderer.gpu().used_bytes().unwrap())
}

#[test]
fn an_effect_takes_memory_once_a_scene_uses_it_and_leaves_no_trace_when_it_ends() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut plain = sunlit_shapes();
    plain.post_process.anti_aliasing = AntiAliasingMode::Taa;
    let (before, mut used_bytes) = draw(&mut renderer, &assets, &plain);

    type Change = fn(&mut RenderScene);
    let effects: [(&str, u64, Change); 5] = [
        ("depth of field", 8, |scene| {
            let lens = &mut scene.post_process.depth_of_field;
            lens.enabled = true;
            lens.focus_distance_m = 1.0;
        }),
        ("motion blur", 8, |scene| {
            scene.post_process.motion_blur.enabled = true;
            scene.post_process.motion_blur.shutter_fraction = 0.5;
        }),
        ("occlusion", 1, |scene| {
            scene.post_process.ambient_occlusion.enabled = true;
        }),
        // With the normals and the roughness that they read.
        ("reflections", 16, |scene| {
            scene.post_process.screen_reflections.quality = ScreenReflectionQuality::High;
        }),
        // Its map is as large in each view, so another test may have made it.
        ("rain", 0, |scene| {
            scene.weather.rain_mm_per_hour = 20.0;
            scene.weather.rain_velocity_mps = Vec3::new(0.0, -8.0, 0.0);
            scene.weather.ground_wetness = 1.0;
        }),
    ];
    for (name, bytes_per_pixel, change) in effects {
        let mut scene = plain.clone();
        change(&mut scene);
        let (changed, with_effect) = draw(&mut renderer, &assets, &scene);
        assert_ne!(changed, before, "{name}");
        assert!(
            with_effect >= used_bytes + bytes_per_pixel * PIXELS,
            "{name}: {used_bytes} to {with_effect} bytes"
        );
        let (after, bytes) = draw(&mut renderer, &assets, &plain);
        assert_eq!(after, before, "after {name}");
        used_bytes = bytes;
    }
}
