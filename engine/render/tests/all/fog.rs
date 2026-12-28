//! What fog does on a dark stage with one lamp. Its look beside other effects is compared in `world_effects.rs`.

use plana_asset::format::{AlphaMode, MaterialRecord};
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_render::camera::Projection;
use plana_render::scene::{
    BuiltinMesh, LocalLight, LocalLightShape, ObjectShape, RenderScene, ShadingOverride, SpotLight,
};
use plana_render::settings::{AntiAliasingMode, VolumetricSettings};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    MadeMaterial, assert_no_complaints, engine_assets, largest_difference, mean_luma, object,
    open_renderer, sunlit_shapes,
};

fn plain(mesh: BuiltinMesh) -> ObjectShape {
    ObjectShape::Builtin {
        mesh,
        checker: false,
    }
}

/// A spotlight shines straight down at night. The light goes through the middle of the picture.
fn stage() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 2.6, -7.2);
    scene.camera.forward = Vec3::new(0.0, -0.292, 0.956).normalize();
    scene.camera.projection = Projection::Perspective {
        fov_y_radians: 50.0_f32.to_radians(),
    };
    scene.post_process.auto_exposure_enabled = false;
    scene.environment.sun_intensity = 0.05;
    scene.environment.sky_intensity = 0.1;
    scene.environment.sky_zenith_color = Vec3::new(0.01, 0.015, 0.04);
    scene.environment.sky_horizon_color = Vec3::new(0.05, 0.06, 0.09);
    scene.environment.ground_color = Vec3::splat(0.03);

    let mut floor = object(1, BuiltinMesh::Plane, WorldPosition::default());
    floor.shape = plain(BuiltinMesh::Plane);
    floor.placement.scale = Vec3::new(20.0, 1.0, 20.0);
    scene.objects = vec![floor];
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 12.0_f32.to_radians(),
        outer_cone_radians: 18.0_f32.to_radians(),
        ..SpotLight::default()
    });
    scene.local_lights = vec![LocalLight {
        direction: Vec3::NEG_Y,
        right: Vec3::X,
        color: Vec3::new(0.85, 0.9, 1.0),
        intensity: 45.0,
        cast_shadows: true,
        ..LocalLight::new(spot, WorldPosition::new(0.0, 4.5, 0.0))
    }];
    scene
}

fn haze() -> VolumetricSettings {
    VolumetricSettings {
        enabled: true,
        density_per_m: 0.05,
        height_density_per_m: 0.05,
        height_falloff_per_m: 0.4,
        anisotropy: 0.35,
        local_light_scatter_scale: 3.0,
        max_distance_m: 40.0,
        ..VolumetricSettings::default()
    }
}

fn haze_with_beams() -> VolumetricSettings {
    VolumetricSettings {
        spot_beams_enabled: true,
        ..haze()
    }
}

/// Hides the lamp from all that lies below.
fn add_plate(scene: &mut RenderScene, width_m: f32) {
    let mut plate = object(2, BuiltinMesh::Box, WorldPosition::new(0.0, 3.6, 0.0));
    plate.shape = plain(BuiltinMesh::Box);
    plate.placement.scale = Vec3::new(width_m, 0.05, width_m);
    scene.objects.push(plate);
}

/// Draws the scene as often as asked, after anything else.
fn draw_anew(renderer: &mut Renderer, scene: &RenderScene, frames: u32) -> Picture {
    renderer.forget_last_frame();
    draw(renderer, scene, frames)
}

fn draw(renderer: &mut Renderer, scene: &RenderScene, frames: u32) -> Picture {
    let assets = engine_assets();
    for _ in 0..frames {
        renderer.draw(scene, &assets, (320, 180)).unwrap();
    }
    renderer.read_picture().unwrap()
}

fn beam_luma(picture: &Picture) -> f64 {
    mean_luma(picture, 152..168, 35..80)
}

fn luma_beside_beam(picture: &Picture) -> f64 {
    mean_luma(picture, 40..80, 35..80)
}

/// How much a pixel of the beam differs from its neighbors.
fn beam_noise(picture: &Picture) -> f64 {
    let luma = |x: u32, y: u32| mean_luma(picture, x..x + 1, y..y + 1);
    let pixels = (20..110).flat_map(|y| (120..200).map(move |x| (x, y)));
    let differences = pixels.map(|(x, y)| {
        let around = luma(x - 1, y) + luma(x + 1, y) + luma(x, y - 1) + luma(x, y + 1);
        (4.0 * luma(x, y) - around).abs()
    });
    differences.sum::<f64>() / f64::from(80 * 90)
}

#[test]
fn a_lamp_shows_in_haze_and_leaves_the_dark_beside_it_dark() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = stage();
    let clear = beam_luma(&draw_anew(&mut renderer, &scene, 9));
    for fog in [haze(), haze_with_beams()] {
        scene.volumetrics = fog;
        let picture = draw_anew(&mut renderer, &scene, 9);
        let beam = beam_luma(&picture);
        let beside = luma_beside_beam(&picture);
        assert!(beam > clear + 0.03, "beam {beam}, without fog {clear}");
        assert!(beside < 0.6 * beam, "beam {beam}, beside it {beside}");
    }
    assert_no_complaints();
}

#[test]
fn a_plate_below_a_lamp_cuts_a_smooth_shadow_into_its_beam() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = stage();
    add_plate(&mut scene, 0.8);
    let clear = beam_luma(&draw_anew(&mut renderer, &scene, 5));
    scene.volumetrics = haze_with_beams();
    let shadowed = draw_anew(&mut renderer, &scene, 32);
    let mut unshadowed_scene = scene.clone();
    unshadowed_scene.local_lights[0].cast_shadows = false;
    let unshadowed = beam_luma(&draw_anew(&mut renderer, &unshadowed_scene, 9)) - clear;
    let left = beam_luma(&shadowed) - clear;
    assert!(unshadowed > 0.05, "the beam adds {unshadowed}");
    assert!(left < 0.5 * unshadowed, "{left} of {unshadowed} is left");

    let noise = beam_noise(&shadowed);
    assert!(noise < 0.0064, "noise {noise}");

    // Not only once many frames are blended.
    let mut scene = stage();
    add_plate(&mut scene, 0.25);
    draw_anew(&mut renderer, &scene, 5);
    scene.volumetrics = haze_with_beams();
    let noise = beam_noise(&draw(&mut renderer, &scene, 2));
    let rest = beam_noise(&draw(&mut renderer, &scene, 32));
    assert!(noise < 1.25 * rest, "noise {noise}, at rest {rest}");
}

#[test]
fn the_default_fog_slices_look_like_five_times_as_many() {
    const FRAMES: u32 = 16;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut mean_picture = |froxel_slices: u32| {
        let mut scene = stage();
        scene.volumetrics = VolumetricSettings {
            froxel_slices,
            ..haze()
        };
        draw_anew(&mut renderer, &scene, 40);
        let mut sums = vec![0_u32; 320 * 180 * 4];
        for _ in 0..FRAMES {
            let picture = draw(&mut renderer, &scene, 1);
            for (sum, byte) in sums.iter_mut().zip(picture.rgba8) {
                *sum += u32::from(byte);
            }
        }
        sums
    };
    let fine = mean_picture(240);
    let default = mean_picture(VolumetricSettings::default().froxel_slices);
    let squares = fine.iter().zip(&default).map(|(fine, default)| {
        let difference = (f64::from(*default) - f64::from(*fine)) / f64::from(FRAMES);
        difference * difference
    });
    let rmse = (squares.sum::<f64>() / fine.len() as f64).sqrt();
    assert!(rmse < 2.0, "differs by {rmse} of 255");
}

#[test]
fn fog_follows_a_lamp_that_changes_within_two_frames() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let cases = [(haze(), 3.0), (haze(), 1.0 / 3.0), (haze_with_beams(), 3.0)];
    for (fog, change) in cases {
        let mut scene = stage();
        scene.post_process.anti_aliasing = AntiAliasingMode::Fxaa;
        scene.volumetrics = fog;
        let before = beam_luma(&draw_anew(&mut renderer, &scene, 40));
        scene.local_lights[0].intensity *= change;
        let soon = beam_luma(&draw(&mut renderer, &scene, 2));
        let settled = beam_luma(&draw(&mut renderer, &scene, 58));
        let whole = settled - before;
        assert!(whole.abs() > 0.01, "from {before} to {settled}");
        assert!(
            (soon - before) / whole >= 0.9,
            "from {before} over {soon} to {settled}"
        );
    }
}

#[test]
fn the_frame_after_a_camera_cut_shows_nothing_of_the_view_before() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let first_place = WorldPosition::new(0.0, 2.6, -7.2);
    let next_place = WorldPosition::new(-2.4, 1.7, -5.2);
    let mut frame_after = |place_before: WorldPosition, camera_cut_key: u64| {
        let mut scene = stage();
        scene.volumetrics = haze();
        scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
        scene.post_process.auto_exposure_enabled = true;
        scene.camera.world_origin = place_before;
        draw_anew(&mut renderer, &scene, 20);
        scene.camera.world_origin = next_place;
        scene.camera_cut_key = camera_cut_key;
        draw(&mut renderer, &scene, 1)
    };
    let expected = frame_after(next_place, 1);
    let after_cut = largest_difference(&frame_after(first_place, 1), &expected);
    let without_cut = largest_difference(&frame_after(first_place, 0), &expected);
    assert!(after_cut <= 2, "differs by {after_cut} of 255");
    assert!(without_cut > 8, "differs by {without_cut} of 255");
}

/// Nothing shines but what a test adds.
fn darkness() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene.post_process.bloom.enabled = false;
    scene.environment.sky_intensity = 0.0;
    scene
}

#[test]
fn fog_in_front_of_a_ball_is_the_same_wherever_the_camera_looks() {
    const DENSITY_PER_M: f32 = 0.05;
    const DISTANCE_M: f32 = 14.0;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut brightest = |yaw_deg: f32, radiance: f32, in_fog: bool| {
        let mut scene = darkness();
        let (sin, cos) = yaw_deg.to_radians().sin_cos();
        scene.camera.forward = Vec3::new(sin, 0.0, -cos);
        let place = WorldPosition::new(0.0, 0.0, -f64::from(DISTANCE_M) - 1.0);
        let mut ball = object(1, BuiltinMesh::Sphere, place);
        ball.shape = plain(BuiltinMesh::Sphere);
        ball.shading = ShadingOverride::Unlit;
        ball.placement.scale = Vec3::splat(2.0);
        ball.tint_color = Vec4::new(radiance, radiance, radiance, 1.0);
        scene.objects = vec![ball];
        scene.volumetrics = VolumetricSettings {
            enabled: in_fog,
            density_per_m: DENSITY_PER_M,
            sun_scatter_scale: 0.0,
            local_light_scatter_scale: 0.0,
            temporal_blend: 0.0,
            ..VolumetricSettings::default()
        };
        let picture = draw_anew(&mut renderer, &scene, 2);
        let greens = picture.rgba8.iter().skip(1).step_by(4);
        greens.copied().max().unwrap()
    };
    let expected = brightest(40.0, (-DENSITY_PER_M * DISTANCE_M).exp(), false);
    for yaw_deg in [0.0, 40.0] {
        let seen = brightest(yaw_deg, 1.0, true);
        assert!(
            expected > 0 && seen.abs_diff(expected) <= 3,
            "{seen} at {yaw_deg} degrees, not {expected}"
        );
    }
}

#[test]
fn light_in_fog_neither_flickers_nor_has_bright_spots() {
    // The fog moves its samples in a circle of this many frames.
    const CIRCLE: u32 = 16;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut draw = |scene: &RenderScene| {
        renderer.draw(scene, &assets, (960, 540)).unwrap();
        renderer.read_picture().unwrap()
    };
    let mut scene = darkness();
    // The finer the froxels, the fewer of them the lamp shines in, and the closer to the camera the nearest are.
    scene.volumetrics = VolumetricSettings {
        enabled: true,
        density_per_m: 0.02,
        froxel_tile_size_pixels: 4,
        ..VolumetricSettings::default()
    };

    let mut lit_by_lamp = scene.clone();
    let place = WorldPosition::new(0.0, 0.0, -12.0);
    lit_by_lamp.local_lights = vec![LocalLight {
        intensity: 2.0,
        range_m: 16.0,
        ..LocalLight::new(LocalLightShape::Point, place)
    }];
    for _ in 0..2 * CIRCLE {
        draw(&lit_by_lamp);
    }
    let glows: Vec<f64> = (0..CIRCLE)
        .map(|_| mean_luma(&draw(&lit_by_lamp), 472..488, 272..288))
        .collect();
    let least = glows.iter().copied().fold(f64::MAX, f64::min);
    let most = glows.iter().copied().fold(0.0, f64::max);
    assert!(least > 0.05 && most < 0.95, "glows from {least} to {most}");
    assert!(most < 1.15 * least, "glows from {least} to {most}");

    scene.environment.sun_intensity = 0.5;
    for _ in 0..CIRCLE {
        draw(&scene);
    }
    let mut last = draw(&scene);
    for _ in 0..CIRCLE {
        let picture = draw(&scene);
        let step = largest_difference(&picture, &last);
        assert!(step <= 8, "a pixel changes by {step} of 255 in a frame");
        last = picture;
    }
    assert!(mean_luma(&last, 0..960, 0..540) > 0.05);
}

/// The same glowing wall far away, once opaque and once of a material that blends but lets nothing through.
fn far_wall_in_rain_haze(alpha_mode: AlphaMode, fog_density_per_m: f32) -> Option<f64> {
    let mut renderer = open_renderer()?;
    let assets = engine_assets();
    let wall = MadeMaterial::new(
        &assets,
        MaterialRecord {
            base_color: [0.0, 0.0, 0.0, 1.0],
            emissive_nits: [4.0, 4.0, 4.0],
            roughness: 1.0,
            alpha_mode,
            ..Default::default()
        },
    );
    let mut scene = sunlit_shapes();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.6, 0.0);
    scene.camera.forward = Vec3::NEG_Z;
    scene.camera.far_plane_m = 3000.0;
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.1;
    // The density of engine/content/prefabs/weather/storm.prefab.json is 0.006.
    scene.weather.fog_density_per_m = fog_density_per_m;
    scene.objects = vec![wall.solid_box(
        WorldPosition::new(0.0, 0.0, -1000.0),
        Vec3::new(1500.0, 600.0, 1.0),
    )];
    for _ in 0..12 {
        renderer.draw(&scene, &assets, (320, 180)).unwrap();
    }
    assert_no_complaints();
    let picture = renderer.read_picture().unwrap();
    Some(mean_luma(&picture, 140..180, 80..90))
}

#[test]
fn weather_fog_hides_a_far_surface_that_blends_as_well_as_an_opaque_one() {
    let Some(clear) = far_wall_in_rain_haze(AlphaMode::Blend, 0.0) else {
        return;
    };
    assert!(clear > 0.7, "the wall shows without fog: {clear}");
    let opaque = far_wall_in_rain_haze(AlphaMode::Opaque, 0.006).unwrap();
    assert!(opaque < clear - 0.2, "fog hides the opaque wall: {opaque}");
    let blended = far_wall_in_rain_haze(AlphaMode::Blend, 0.006).unwrap();
    assert!(
        (blended - opaque).abs() < 0.05,
        "blended {blended}, opaque {opaque}"
    );
}

/// A lamp shines straight down through haze in front of a black wall.
fn beam_before_wall(alpha_mode: AlphaMode) -> Option<(f64, f64)> {
    let mut renderer = open_renderer()?;
    let assets = engine_assets();
    let wall = MadeMaterial::new(
        &assets,
        MaterialRecord {
            base_color: [0.0, 0.0, 0.0, 1.0],
            roughness: 1.0,
            alpha_mode,
            ..Default::default()
        },
    );
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 2.6, -7.2);
    scene.camera.forward = Vec3::new(0.0, -0.1, 1.0).normalize();
    scene.camera.projection = Projection::Perspective {
        fov_y_radians: 50.0_f32.to_radians(),
    };
    scene.post_process.auto_exposure_enabled = false;
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.02;
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 12.0_f32.to_radians(),
        outer_cone_radians: 18.0_f32.to_radians(),
        ..SpotLight::default()
    });
    scene.local_lights = vec![LocalLight {
        direction: Vec3::NEG_Y,
        right: Vec3::X,
        intensity: 45.0,
        ..LocalLight::new(spot, WorldPosition::new(0.0, 4.5, 0.0))
    }];
    scene.volumetrics = VolumetricSettings {
        enabled: true,
        spot_beams_enabled: true,
        density_per_m: 0.05,
        local_light_scatter_scale: 3.0,
        max_distance_m: 40.0,
        ..VolumetricSettings::default()
    };
    // Four meters behind the beam.
    scene.objects = vec![wall.solid_box(
        WorldPosition::new(0.0, 0.0, 4.0),
        Vec3::new(30.0, 20.0, 0.2),
    )];
    for _ in 0..12 {
        renderer.draw(&scene, &assets, (320, 180)).unwrap();
    }
    assert_no_complaints();
    let picture = renderer.read_picture().unwrap();
    let beam = mean_luma(&picture, 152..168, 60..100);
    let beside = mean_luma(&picture, 30..60, 60..100);
    Some((beam, beside))
}

#[test]
fn a_beam_shows_before_a_surface_that_blends() {
    let Some((beam, beside)) = beam_before_wall(AlphaMode::Opaque) else {
        return;
    };
    assert!(beam > beside + 0.03, "opaque: {beam} beside {beside}");
    let (blended_beam, blended_beside) = beam_before_wall(AlphaMode::Blend).unwrap();
    assert!(
        blended_beam - blended_beside > 0.7 * (beam - beside),
        "blended: {blended_beam} beside {blended_beside}, opaque: {beam} beside {beside}"
    );
}
