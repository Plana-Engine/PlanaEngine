use plana_core::math::{Quat, Vec3, WorldPosition};

use plana_render::Renderer;
use plana_render::scene::{BuiltinMesh, RenderScene};
use plana_render::settings::AntiAliasingMode;

use crate::pictures::{assert_no_complaints, engine_assets, object, open_renderer};

/// A box in the little light of a dark room.
fn dark_scene() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::FORWARD;
    scene.environment.sun_intensity = 0.05;
    scene.environment.sky_intensity = 0.05;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = true;
    scene.post_process.force_instant_exposure = true;
    let mut cube = object(1, BuiltinMesh::Box, WorldPosition::new(0.0, 0.0, -3.0));
    cube.placement.scale = Vec3::splat(1.6);
    cube.placement.rotation = Quat::from_axis_angle(Vec3::UP, 0.6);
    scene.objects = vec![cube];
    scene
}

/// The mean brightness of the picture, 1 for white.
fn brightness(renderer: &mut Renderer, scene: &RenderScene) -> f64 {
    for _ in 0..2 {
        renderer.draw(scene, &engine_assets(), (320, 240)).unwrap();
    }
    let picture = renderer.read_picture().unwrap();
    let luma = |pixel: &[u8]| {
        let [red, green, blue] = [pixel[0], pixel[1], pixel[2]].map(f64::from);
        (0.2126 * red + 0.7152 * green + 0.0722 * blue) / 255.0
    };
    let pixels = picture.rgba8.chunks(4);
    let count = pixels.len() as f64;
    pixels.map(luma).sum::<f64>() / count
}

fn fixed(mut scene: RenderScene) -> RenderScene {
    scene.post_process.auto_exposure_enabled = false;
    scene
}

#[test]
fn a_limit_of_0_ev_keeps_a_dark_room_dark() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let manual = brightness(&mut renderer, &fixed(dark_scene()));
    let brightened = brightness(&mut renderer, &dark_scene());
    let mut capped = dark_scene();
    capped.post_process.auto_exposure_max_compensation_ev = 0.0;
    let kept = brightness(&mut renderer, &capped);
    assert!(brightened > manual * 1.5, "{brightened} from {manual}");
    assert!(kept <= manual + 0.004, "{kept} from {manual}");
    assert_no_complaints();
}

#[test]
fn the_exposure_makes_up_its_share_of_the_gap_to_middle_grey() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut dark = dark_scene();
    let advanced = &mut dark.post_process.advanced;
    advanced.local_exposure_highlight_contrast_scale = 1.0;
    advanced.local_exposure_shadow_contrast_scale = 1.0;
    let manual = brightness(&mut renderer, &fixed(dark.clone()));
    let [none, half, full] = [0.0, 0.5, 1.0].map(|share| {
        dark.post_process.advanced.exposure_compensated_fraction = share;
        brightness(&mut renderer, &dark)
    });
    assert!((none - manual).abs() < 0.004, "{none} from {manual}");
    assert!(half > none + 0.01, "{half} from {none}");
    assert!(full > half + 0.01, "{full} from {half}");

    dark.post_process.advanced.exposure_min_metered_ratio = 0.0005;
    dark.post_process.auto_exposure_max_compensation_ev = 8.0;
    let [by_darkest, by_brightest] = [(0.0, 0.1), (0.9, 1.0)].map(|(low, high)| {
        dark.post_process.advanced.exposure_metered_low_fraction = low;
        dark.post_process.advanced.exposure_metered_high_fraction = high;
        brightness(&mut renderer, &dark)
    });
    assert!(
        by_darkest > by_brightest + 0.01,
        "{by_darkest} and {by_brightest}"
    );
    assert_no_complaints();
}

#[test]
fn local_exposure_brings_dark_areas_up_and_leaves_a_fixed_exposure_alone() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let with_contrast = |shadow_contrast_scale| {
        let mut scene = dark_scene();
        let advanced = &mut scene.post_process.advanced;
        advanced.exposure_compensated_fraction = 0.0;
        advanced.local_exposure_highlight_contrast_scale = 1.0;
        advanced.local_exposure_shadow_contrast_scale = shadow_contrast_scale;
        scene
    };
    let [off, weak, strong] =
        [1.0, 0.8, 0.5].map(|contrast| brightness(&mut renderer, &with_contrast(contrast)));
    assert!(weak > off + 0.005, "{weak} from {off}");
    assert!(strong > weak + 0.005, "{strong} from {weak}");
    let [off, strong] =
        [1.0, 0.5].map(|contrast| brightness(&mut renderer, &fixed(with_contrast(contrast))));
    assert!((strong - off).abs() < 1e-6, "{strong} from {off}");
    assert_no_complaints();
}
