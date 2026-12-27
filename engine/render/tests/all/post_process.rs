use plana_core::math::WorldPosition;
use plana_render::scene::RenderScene;
use plana_render::settings::AntiAliasingMode;

use crate::pictures::{assert_looks_like, assert_no_complaints, open_renderer, sunlit_shapes};

/// Draws the shapes in the sun with a change for each frame, and compares the last frame with C++.
pub fn assert_frames_look_like<const N: usize>(cases: [(&str, u32, fn(&mut RenderScene, u32)); N]) {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for (picture, frames, change) in cases {
        renderer.forget_last_frame();
        for frame in 0..frames {
            let mut scene = sunlit_shapes();
            change(&mut scene, frame);
            renderer.draw(&scene, (320, 180)).unwrap();
        }
        let drawn = renderer.read_picture().unwrap();
        assert_looks_like(&drawn, &format!("{picture}.png"));
    }
    assert_no_complaints();
}

#[test]
fn edges_are_smooth_in_still_and_moving_pictures() {
    assert_frames_look_like([
        ("taa_still", 16, |scene, _| {
            scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
        }),
        ("taa_moving", 16, |scene, frame| {
            scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
            scene.camera.world_origin = WorldPosition::new(0.02 * f64::from(frame), 1.6, 3.6);
        }),
        ("fxaa", 2, |scene, _| {
            scene.post_process.anti_aliasing = AntiAliasingMode::Fxaa;
        }),
    ]);
}

#[test]
fn a_lens_darkens_the_corners_and_film_has_grain() {
    assert_frames_look_like([("screen_effects", 2, |scene, _| {
        let effects = &mut scene.post_process.screen_effects;
        effects.vignette_strength = 0.6;
        effects.film_grain_strength = 0.1;
    })]);
}
