use plana_asset::asset_manager::AssetManager;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_render::scene::{
    DebugLine, LocalLight, LocalLightShape, Placement, RenderScene, SpotLight,
};
use plana_render::settings::{
    AntiAliasingMode, ColorLut, ToneCurveSettings, ToneMapOperator, VisualizationMode,
};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    assert_looks_like, assert_no_complaints, engine_assets, open_renderer, sunlit_shapes,
};

/// Draws the shapes in the sun with a change for each frame, and compares the last frame with the picture of this name.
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

fn draw_twice(renderer: &mut Renderer, scene: &RenderScene) -> Picture {
    for _ in 0..2 {
        renderer.draw(scene, &engine_assets(), (320, 180)).unwrap();
    }
    renderer.read_picture().unwrap()
}

/// The largest change of a channel, and the mean one.
fn difference(a: &Picture, b: &Picture) -> (u8, f64) {
    let changes = || a.rgba8.iter().zip(&b.rgba8).map(|(a, b)| a.abs_diff(*b));
    let sum: f64 = changes().map(f64::from).sum();
    (changes().max().unwrap_or(0), sum / a.rgba8.len() as f64)
}

#[test]
fn motion_blur_leaves_a_still_picture_alone_and_smears_an_object_that_moves() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut blur_change = |moved_m: f64| {
        let [sharp, blurred] = [false, true].map(|enabled| {
            let mut scene = sunlit_shapes();
            scene.post_process.motion_blur.enabled = enabled;
            let ball = &mut scene.objects[1];
            ball.previous_placement = Some(Placement {
                position: WorldPosition::new(-moved_m, 0.5, 0.0),
                ..ball.placement
            });
            draw_twice(&mut renderer, &scene)
        });
        difference(&sharp, &blurred)
    };
    let (still, _) = blur_change(0.0);
    assert!(still <= 1, "{still}");
    let (moving, _) = blur_change(0.25);
    assert!(moving > 24, "{moving}");
    assert_no_complaints();
}

#[test]
fn the_light_of_a_diffusion_filter_never_darkens_the_picture() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let [plain, diffused] = [0.0, 0.5].map(|strength| {
        let mut scene = sunlit_shapes();
        scene.post_process.bloom.enabled = true;
        scene.post_process.bloom.diffusion_strength = strength;
        draw_twice(&mut renderer, &scene)
    });
    let channels = plain.rgba8.iter().zip(&diffused.rgba8);
    let darker = channels.filter(|(plain, diffused)| diffused.saturating_add(1) < **plain);
    assert!(darker.count() * 1000 < plain.rgba8.len());
    let (largest, _) = difference(&plain, &diffused);
    assert!(largest > 8, "{largest}");
    assert_no_complaints();
}

#[test]
fn film_grain_is_another_one_in_each_frame() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.post_process.screen_effects.film_grain_strength = 0.1;
    let first = draw_twice(&mut renderer, &scene);
    let next = draw_twice(&mut renderer, &scene);
    let (_, mean) = difference(&first, &next);
    assert!(mean > 1.0, "{mean}");
    assert_no_complaints();
}

#[test]
fn each_value_of_a_tone_curve_changes_the_picture_at_once() {
    type Change = fn(&mut ToneCurveSettings);
    let changes: [(ToneMapOperator, Change); 8] = [
        (ToneMapOperator::Neutral, |curve| {
            curve.neutral_compression_start_ratio = 0.3;
        }),
        (ToneMapOperator::AgxPunchy, |curve| {
            curve.agx_punchy_exponent = 2.0;
        }),
        (ToneMapOperator::AgxPunchy, |curve| {
            curve.agx_punchy_saturation = 0.0;
        }),
        (ToneMapOperator::Gt, |curve| curve.gt_toe_exponent = 2.5),
        (ToneMapOperator::Gt, |curve| {
            curve.gt_pedestal_fraction = 0.1;
        }),
        (ToneMapOperator::Gt7, |curve| {
            curve.gt7_paper_white_nits = 600.0;
        }),
        (ToneMapOperator::Gt7, |curve| curve.gt7_toe_strength = 2.5),
        (ToneMapOperator::Gt7, |curve| {
            curve.gt7_linear_section_fraction = 0.1;
        }),
    ];
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for (index, (tone_mapper, change)) in changes.into_iter().enumerate() {
        let mut scene = sunlit_shapes();
        scene.post_process.tone_mapper = tone_mapper;
        let before = draw_twice(&mut renderer, &scene);
        change(&mut scene.post_process.tone_curve);
        let changed = draw_twice(&mut renderer, &scene);
        scene.post_process.tone_curve = ToneCurveSettings::default();
        let after = draw_twice(&mut renderer, &scene);
        assert!(difference(&before, &changed).1 > 0.0, "change {index}");
        assert_eq!(difference(&before, &after), (0, 0.0), "change {index}");
    }
    assert_no_complaints();
}

#[test]
fn each_quality_value_of_light_and_shadow_changes_the_picture_at_once() {
    let changes: [fn(&mut RenderScene); 8] = [
        |scene| scene.post_process.advanced.sun_shadow_filter_scale = 3.0,
        |scene| scene.post_process.advanced.local_shadow_filter_scale = 2.0,
        |scene| scene.post_process.advanced.contact_shadow_thickness_m = 0.5,
        |scene| scene.post_process.advanced.contact_shadow_steps = 4,
        |scene| scene.post_process.advanced.sky_gradient_cube_resolution = 64,
        |scene| scene.post_process.advanced.sky_light_sample_count = 16,
        |scene| scene.environment.shadow_map_resolution = 1024,
        |scene| scene.local_light_settings.shadow_atlas_resolution = 1024,
    ];
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.environment.contact_shadow_length_m = 0.4;
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.3,
        outer_cone_radians: 0.6,
        ..SpotLight::default()
    });
    scene.local_lights = vec![LocalLight {
        direction: Vec3::new(-0.6, -1.0, 0.0).normalize(),
        intensity: 12.0,
        cast_shadows: true,
        ..LocalLight::new(spot, WorldPosition::new(2.0, 3.0, 0.0))
    }];
    let before = draw_twice(&mut renderer, &scene);
    for (index, change) in changes.into_iter().enumerate() {
        let mut other = scene.clone();
        change(&mut other);
        let changed = draw_twice(&mut renderer, &other);
        let after = draw_twice(&mut renderer, &scene);
        assert!(difference(&before, &changed).1 > 0.0, "change {index}");
        assert_eq!(difference(&before, &after), (0, 0.0), "change {index}");
    }
    assert_no_complaints();
}

#[test]
fn a_view_of_values_shows_them_without_any_look() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.post_process.visualization_mode = VisualizationMode::WorldNormal;
    let plain = draw_twice(&mut renderer, &scene);
    let post = &mut scene.post_process;
    post.auto_exposure_enabled = true;
    post.exposure_compensation_ev = 2.0;
    post.bloom.enabled = true;
    post.bloom.threshold_ratio = 0.0;
    post.depth_of_field.enabled = true;
    post.depth_of_field.aperture_f_stop = 0.4;
    post.color_grading.enabled = true;
    post.color_grading.saturation = 0.0;
    post.screen_effects.vignette_strength = 1.0;
    post.screen_effects.film_grain_strength = 1.0;
    post.tone_mapper = ToneMapOperator::Aces;
    let with_a_look = draw_twice(&mut renderer, &scene);
    assert_eq!(difference(&plain, &with_a_look), (0, 0.0));
    assert_no_complaints();
}
