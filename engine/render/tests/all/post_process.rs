use plana_asset::asset_manager::AssetManager;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_render::scene::{DebugLine, RenderScene};
use plana_render::settings::{AntiAliasingMode, ColorLut, ToneMapOperator};

use crate::pictures::{
    assert_looks_like, assert_no_complaints, engine_assets, open_renderer, sunlit_shapes,
};

/// Draws the shapes in the sun with a change for each frame, and compares the last frame with C++.
pub fn assert_frames_look_like<const N: usize>(cases: [(&str, u32, fn(&mut RenderScene, u32)); N]) {
    assert_frames_with_assets_look_like(&engine_assets(), cases);
}

pub fn assert_frames_with_assets_look_like<const N: usize>(
    assets: &AssetManager,
    cases: [(&str, u32, fn(&mut RenderScene, u32)); N],
) {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for (picture, frames, change) in cases {
        renderer.forget_last_frame();
        for frame in 0..frames {
            let mut scene = sunlit_shapes();
            change(&mut scene, frame);
            renderer.draw(&scene, assets, (320, 180)).unwrap();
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

#[test]
fn a_lens_blurs_what_is_out_of_focus_and_what_moves() {
    assert_frames_look_like([
        ("depth_of_field", 2, |scene, _| {
            let lens = &mut scene.post_process.depth_of_field;
            lens.enabled = true;
            lens.focus_distance_m = 3.9;
            lens.aperture_f_stop = 0.4;
        }),
        ("motion_blur", 3, |scene, frame| {
            scene.post_process.motion_blur.enabled = true;
            scene.camera.world_origin = WorldPosition::new(0.15 * f64::from(frame), 1.6, 3.6);
        }),
    ]);
}

#[test]
fn bright_places_glow() {
    assert_frames_look_like([
        ("bloom", 2, |scene, _| {
            let bloom = &mut scene.post_process.bloom;
            bloom.enabled = true;
            bloom.threshold_ratio = 0.5;
            bloom.intensity_scale = 0.3;
        }),
        ("bloom_diffusion", 2, |scene, _| {
            let bloom = &mut scene.post_process.bloom;
            bloom.enabled = true;
            bloom.diffusion_strength = 0.6;
        }),
    ]);
}

#[test]
fn the_exposure_follows_the_light() {
    assert_frames_look_like([("auto_exposure", 6, |scene, _| {
        scene.environment.sun_intensity = 0.3;
        scene.environment.sky_intensity = 0.1;
        scene.post_process.auto_exposure_enabled = true;
    })]);
}

/// Swaps the colors around, so that a table read along the wrong axis shows.
fn swapping_lut() -> ColorLut {
    const SIZE: u32 = 16;
    let byte = |value: u32| ((value * 255 + (SIZE - 1) / 2) / (SIZE - 1)) as u8;
    let mut strip = Vec::new();
    for green in 0..SIZE {
        for blue in 0..SIZE {
            for red in 0..SIZE {
                strip.extend([byte(blue), byte(red), byte(green), 255]);
            }
        }
    }
    ColorLut {
        size: SIZE,
        revision: 7,
        strip_rgba8: strip.into(),
    }
}

#[test]
fn colors_are_graded_and_mapped_by_tables() {
    assert_frames_look_like([
        ("color_grading", 2, |scene, _| {
            let grading = &mut scene.post_process.color_grading;
            grading.enabled = true;
            grading.shadow_tint = Vec3::new(0.8, 0.9, 1.2);
            grading.highlight_tint = Vec3::new(1.1, 1.0, 0.9);
            grading.contrast = 1.2;
            grading.saturation = 0.8;
            grading.lut_strength = 0.7;
            grading.lut = Some(swapping_lut());
        }),
        ("tony_mc_mapface", 2, |scene, _| {
            scene.post_process.tone_mapper = ToneMapOperator::TonyMcMapface;
        }),
    ]);
}

#[test]
fn debug_lines_and_the_outline_of_a_selection_lie_over_the_picture() {
    assert_frames_look_like([
        ("debug_lines", 2, |scene, _| {
            scene.debug_lines = vec![
                DebugLine {
                    start: Vec3::new(-2.0, -1.1, -3.6),
                    end: Vec3::new(2.0, -1.1, -3.7),
                    color: Vec4::new(0.0, 1.0, 0.0, 1.0),
                    depth_test: true,
                },
                DebugLine {
                    start: Vec3::new(-2.0, -1.0, -4.2),
                    end: Vec3::new(2.0, -0.9, -4.2),
                    color: Vec4::new(1.0, 1.0, 0.0, 1.0),
                    depth_test: false,
                },
            ];
        }),
        ("selection", 2, |scene, _| {
            scene.selected_entity_ids.insert(3);
        }),
    ]);
}
