use plana_asset::format::{MaterialRecord, PartRole, ShadingModel};
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::Renderer;
use plana_render::camera::Projection;
use plana_render::reflection_probes::{MAX_REFLECTION_PROBES, order_reflection_probes};
use plana_render::scene::{
    BuiltinMesh, GiVolume, LocalLight, LocalLightShape, ObjectShape, ReflectionProbe, RenderScene,
    SpotLight,
};
use plana_render::settings::AntiAliasingMode;

use crate::pictures::{
    add_material, assert_no_complaints, engine_assets, logged_with, mean_difference, mean_luma,
    open_renderer,
};
use crate::probe_gi::solid_box;

const SIZE: (u32, u32) = (320, 240);

fn probe(entity_id: u64, half_extents_m: Vec3, x: f64) -> ReflectionProbe {
    ReflectionProbe {
        entity_id,
        position: WorldPosition::new(x, 1.0, 0.0),
        half_extents_m,
        blend_distance_m: 1.0,
        recapture_serial: 0,
    }
}

#[test]
fn probes_light_from_the_smallest_box_to_the_largest() {
    let camera = WorldPosition::new(0.0, 1.0, 0.0);
    let probes = [
        probe(1, Vec3::new(10.0, 5.0, 10.0), 0.0),
        probe(2, Vec3::splat(2.0), 0.0),
        probe(3, Vec3::new(4.0, 2.0, 4.0), 0.0),
    ];
    assert_eq!(order_reflection_probes(&probes, camera), [1, 2, 0]);
    let many: Vec<_> = (0..MAX_REFLECTION_PROBES as u64 + 2)
        .map(|index| probe(100 + index, Vec3::splat(1.0 + index as f32), 0.0))
        .collect();
    let order = order_reflection_probes(&many, camera);
    assert_eq!(order, (0..MAX_REFLECTION_PROBES).collect::<Vec<_>>());
}

#[test]
fn the_room_of_the_camera_keeps_its_probe_among_many_smaller_ones() {
    let rooms: Vec<_> = (0..MAX_REFLECTION_PROBES as u64 + 4)
        .map(|index| {
            let half = if index == 0 { 6.0 } else { 1.0 };
            probe(1 + index, Vec3::splat(half), 20.0 * index as f64)
        })
        .collect();
    let order = order_reflection_probes(&rooms, WorldPosition::new(5.0, 1.0, 0.0));
    assert_eq!(order, [1, 2, 3, 4, 5, 6, 7, 0]);
}

/// A room without a door, dark but for the light of the sky, which comes in only where no probe says otherwise.
fn closed_room(has_probe: bool) -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.5, 1.5);
    scene.camera.forward = Vec3::new(0.0, -1.5, -2.0).normalize();
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene.environment.sun_intensity = 0.0;
    scene.objects = [
        ([0.0, -0.1, 0.0], [6.4, 0.2, 6.4]),
        ([0.0, 3.1, 0.0], [6.4, 0.2, 6.4]),
        ([3.1, 1.5, 0.0], [0.2, 3.4, 6.4]),
        ([-3.1, 1.5, 0.0], [0.2, 3.4, 6.4]),
        ([0.0, 1.5, 3.1], [6.4, 3.4, 0.2]),
        ([0.0, 1.5, -3.1], [6.4, 3.4, 0.2]),
    ]
    .map(|(center, size)| {
        let mut wall = solid_box(center, size);
        wall.tint_color = Vec4::new(0.3, 0.3, 0.3, 1.0);
        wall
    })
    .into();
    if has_probe {
        scene.reflection_probes = vec![ReflectionProbe {
            position: WorldPosition::new(0.0, 1.5, 0.0),
            blend_distance_m: 0.5,
            ..probe(42, Vec3::new(3.5, 2.0, 3.5), 0.0)
        }];
    }
    scene
}

fn lamp(position: WorldPosition, intensity: f32) -> LocalLight {
    LocalLight {
        intensity,
        range_m: 10.0,
        entity_id: 7,
        ..LocalLight::new(LocalLightShape::Point, position)
    }
}

fn draw(renderer: &mut Renderer, scene: &RenderScene, frames: u32) {
    let assets = engine_assets();
    for _ in 0..frames {
        renderer.draw(scene, &assets, SIZE).unwrap();
    }
}

/// Of the middle of the last picture.
fn luma(renderer: &Renderer) -> f64 {
    let picture = renderer.read_picture().unwrap();
    mean_luma(&picture, 80..240, 60..180)
}

#[test]
fn more_probes_than_there_is_room_for_are_reported_once() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = closed_room(true);
    let others = 0..MAX_REFLECTION_PROBES as u64;
    scene
        .reflection_probes
        .extend(others.map(|index| probe(100 + index, Vec3::splat(1.0), 20.0 + index as f64)));
    draw(&mut renderer, &scene, 3);
    assert_eq!(logged_with("reflection probes; only the 8").len(), 1);
}

#[test]
fn a_probe_in_a_closed_room_takes_the_place_of_the_sky() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    draw(&mut renderer, &closed_room(false), 3);
    assert_eq!(renderer.reflection_probe_counts().in_use, 0);
    let under_sky = luma(&renderer);
    draw(&mut renderer, &closed_room(true), 10);
    let counts = renderer.reflection_probe_counts();
    assert_eq!((counts.in_use, counts.captures), (1, 1));
    let with_probe = luma(&renderer);
    println!("under the sky {under_sky}, with a probe {with_probe}");
    assert!(under_sky > 0.04 && with_probe < under_sky * 0.7 && with_probe > 0.002);
    assert_no_complaints();
}

#[test]
fn a_probe_lights_a_room_with_a_lamp_the_same_under_a_black_sky() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut luma_of_room = |has_probe, sky_intensity| {
        let mut scene = closed_room(has_probe);
        scene.environment.sky_intensity = sky_intensity;
        scene.local_lights = vec![lamp(WorldPosition::new(0.0, 2.5, 0.0), 2.0)];
        draw(&mut renderer, &scene, 10);
        luma(&renderer)
    };
    let lamp_only = luma_of_room(false, 0.0);
    let black_sky = luma_of_room(true, 0.0);
    let faint_sky = luma_of_room(true, 0.01);
    println!("lamp only {lamp_only}, black sky {black_sky}, faint sky {faint_sky}");
    assert!(black_sky > lamp_only * 1.05);
    assert!((black_sky - faint_sky).abs() < faint_sky * 0.02);
    assert_no_complaints();
}

/// How far the picture of `scene` differs when its probe is captured for `other_view` instead.
fn difference_when_captured_for(
    renderer: &mut Renderer,
    scene: &RenderScene,
    other_view: &RenderScene,
) -> f64 {
    draw(renderer, other_view, 10);
    draw(renderer, scene, 10);
    let captured_before = renderer.read_picture().unwrap();
    let captures = renderer.reflection_probe_counts().captures;
    let mut again = scene.clone();
    again.reflection_probes[0].recapture_serial += 1;
    draw(renderer, &again, 10);
    assert!(renderer.reflection_probe_counts().captures > captures);
    assert!(luma(renderer) > 0.004);
    mean_difference(&captured_before, &renderer.read_picture().unwrap())
}

#[test]
fn a_probe_captures_the_same_room_under_an_orthographic_camera() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut perspective = closed_room(true);
    perspective.environment.sky_intensity = 0.0;
    perspective.local_lights = vec![lamp(WorldPosition::new(0.0, 2.5, 0.0), 20.0)];
    let mut orthographic = perspective.clone();
    orthographic.camera.projection = Projection::Orthographic { height_m: 2.0 };
    let difference = difference_when_captured_for(&mut renderer, &orthographic, &perspective);
    assert!(difference < 0.0002, "{difference}");
    assert_no_complaints();
}

#[test]
fn a_probe_sees_the_shadow_of_a_lamp_that_the_camera_does_not_look_at() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut toward_lamp = closed_room(true);
    toward_lamp.environment.sky_intensity = 0.0;
    toward_lamp.camera.world_origin = WorldPosition::new(0.0, 1.5, -1.0);
    toward_lamp.camera.forward = Vec3::Z;
    let behind_the_wall = LocalLight {
        range_m: 5.0,
        cast_shadows: true,
        ..lamp(WorldPosition::new(0.0, 1.5, 4.5), 200.0)
    };
    toward_lamp.local_lights = vec![
        lamp(WorldPosition::new(0.0, 2.5, -1.5), 2.0),
        behind_the_wall,
    ];
    let mut away_from_lamp = toward_lamp.clone();
    away_from_lamp.camera.forward = Vec3::NEG_Z;
    let difference = difference_when_captured_for(&mut renderer, &away_from_lamp, &toward_lamp);
    assert!(difference < 0.0002, "{difference}");
    assert_no_complaints();
}

#[test]
fn a_settling_picture_keeps_its_shadows_when_a_probe_is_captured_meanwhile() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = closed_room(true);
    scene.environment.sky_intensity = 0.0;
    scene.camera.forward = Vec3::NEG_Z;
    scene.objects.push(solid_box([0.0, 1.0, -1.5], [0.5; 3]));
    // One in view, and one behind the camera that only the probe sees.
    scene.local_lights = [-0.5, 2.5]
        .map(|z| LocalLight {
            cast_shadows: true,
            ..lamp(WorldPosition::new(0.0, 2.5, z), 20.0)
        })
        .to_vec();
    renderer.settle(&scene, &engine_assets(), SIZE).unwrap();
    assert_eq!(renderer.reflection_probe_counts().captures, 1);
    let settled = renderer.read_picture().unwrap();
    draw(&mut renderer, &scene, 1);
    let with_all_shadows = renderer.read_picture().unwrap();
    assert!(luma(&renderer) > 0.01);
    let difference = mean_difference(&settled, &with_all_shadows);
    assert!(difference < 0.0002, "{difference}");
    assert_no_complaints();
}

#[test]
fn another_resolution_captures_the_probe_again() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = closed_room(true);
    let mut picture_at = |resolution, captures| {
        scene.post_process.reflection_probe_resolution = resolution;
        draw(&mut renderer, &scene, 10);
        let counts = renderer.reflection_probe_counts();
        assert_eq!((counts.in_use, counts.captures), (1, captures));
        renderer.read_picture().unwrap()
    };
    let before = picture_at(128, 1);
    picture_at(256, 2);
    assert_eq!(picture_at(128, 3), before);
    assert_no_complaints();
}

#[test]
fn every_probe_is_captured_while_the_sun_keeps_turning() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = closed_room(true);
    scene
        .reflection_probes
        .push(probe(43, Vec3::new(4.0, 2.0, 4.0), 0.0));
    scene.environment.sun_intensity = 1.0;
    for frame in 0..70_u8 {
        scene.direction_to_sun = Vec3::new(0.5, 0.8, 0.001 * f32::from(frame)).normalize();
        draw(&mut renderer, &scene, 1);
    }
    assert_eq!(renderer.reflection_probe_counts().in_use, 2);
    draw(&mut renderer, &scene, 20);
    let settled = renderer.reflection_probe_counts();
    draw(&mut renderer, &scene, 40);
    assert_eq!(renderer.reflection_probe_counts(), settled);
    assert_no_complaints();
}

#[test]
fn a_captured_probe_follows_the_exposure_of_the_camera_at_once() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut luma_at = |probe_id, ev100: f32, frames| {
        // The light in a scene is already multiplied by the camera's exposure.
        let mut scene = closed_room(false);
        scene.reflection_probes = vec![probe(probe_id, Vec3::new(4.0, 2.0, 4.0), 0.0)];
        scene.environment.sky_intensity = 0.0;
        scene.post_process.camera_exposure_ev100 = ev100;
        let intensity = 40.0 * (-ev100).exp2();
        scene.local_lights = vec![lamp(WorldPosition::new(0.0, 2.5, 0.0), intensity)];
        draw(&mut renderer, &scene, frames);
        assert_eq!(renderer.reflection_probe_counts().in_use, 1);
        luma(&renderer)
    };
    let before = luma_at(42, 0.0, 10);
    let after = luma_at(42, 3.0, 1);
    let captured_after = luma_at(43, 3.0, 10);
    println!("before {before}, after {after}, captured after it {captured_after}");
    assert!(before > after && captured_after > 0.008);
    assert!((after - captured_after).abs() < captured_after * 0.02);
    assert_no_complaints();
}

#[test]
fn a_probe_shows_the_light_that_gi_brings_into_the_room() {
    const MIRROR: &str = "engine://test/mirror";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    if !renderer.traces_rays() {
        println!("SKIP: the graphics device traces no rays");
        return;
    }
    let assets = engine_assets();
    let mirror = MaterialRecord {
        metallic: 1.0,
        roughness: 0.0,
        ..MaterialRecord::default()
    };
    let _mirror = add_material(&assets, MIRROR, mirror);
    // The lamp lights only the floor under it, so the upper walls have nothing but the light of the GI.
    let mut scene = closed_room(true);
    scene.environment.sky_intensity = 0.0;
    for wall in &mut scene.objects {
        wall.tint_color = Vec4::new(0.8, 0.8, 0.8, 1.0);
    }
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.4,
        outer_cone_radians: 0.6,
        ..SpotLight::default()
    });
    scene.local_lights = vec![LocalLight {
        direction: Vec3::NEG_Y,
        intensity: 40.0,
        range_m: 10.0,
        ..LocalLight::new(spot, WorldPosition::new(0.0, 2.8, 0.0))
    }];
    scene.gi_volumes = vec![GiVolume {
        entity_id: 1,
        position: WorldPosition::new(0.0, 1.5, 0.0),
        half_extents_m: Vec3::new(3.0, 1.5, 3.0),
        probe_spacing_m: 1.0,
    }];
    let mut ball = solid_box([0.0, 1.5, -1.5], [1.0; 3]);
    ball.shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Sphere,
        checker: false,
    };
    ball.material = Some(StringId::new(MIRROR));
    ball.tint_color = Vec4::splat(1.0);
    scene.objects.push(ball);
    scene.camera.world_origin = WorldPosition::new(0.0, 1.5, 2.0);
    let mut luma_of_center = |forward, frames| {
        scene.camera.forward = forward;
        for _ in 0..frames {
            renderer.draw(&scene, &assets, SIZE).unwrap();
        }
        mean_luma(&renderer.read_picture().unwrap(), 156..164, 116..124)
    };
    // The middle of the ball mirrors the wall behind the camera.
    let mirrored = luma_of_center(Vec3::NEG_Z, 80);
    let wall = luma_of_center(Vec3::Z, 1);
    println!("wall {wall}, its reflection {mirrored}");
    assert!(wall > 0.1 && mirrored > wall * 0.8 && mirrored < wall * 1.2);
    assert_no_complaints();
}

#[test]
fn a_probe_draws_toon_surfaces_by_the_settings_of_the_scene() {
    const MIRROR: &str = "engine://test/mirror";
    const TOON: &str = "engine://test/toon_wall";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mirror = MaterialRecord {
        metallic: 1.0,
        roughness: 0.0,
        ..MaterialRecord::default()
    };
    let toon = MaterialRecord {
        shading_model: ShadingModel::Toon,
        part_role: PartRole::Cloth,
        ..MaterialRecord::default()
    };
    let _in_use = [
        add_material(&assets, MIRROR, mirror),
        add_material(&assets, TOON, toon),
    ];
    let mut scene = closed_room(true);
    scene.environment.sky_intensity = 0.0;
    scene.local_lights = vec![lamp(WorldPosition::new(0.0, 2.5, 0.0), 4.0)];
    for wall in &mut scene.objects {
        wall.material = Some(StringId::new(TOON));
    }
    let mut ball = solid_box([0.0, 1.5, -1.5], [1.0; 3]);
    ball.shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Sphere,
        checker: false,
    };
    ball.material = Some(StringId::new(MIRROR));
    ball.tint_color = Vec4::splat(1.0);
    scene.objects.push(ball);
    scene.camera.world_origin = WorldPosition::new(0.0, 1.5, 2.0);
    // How much of its light the wall behind the camera keeps, seen directly and in the ball.
    let mut luma_with = |direct_scale, forward| {
        scene.toon.shading.light.direct_scale = direct_scale;
        scene.camera.forward = forward;
        scene.reflection_probes[0].recapture_serial += 1;
        for _ in 0..10 {
            renderer.draw(&scene, &assets, SIZE).unwrap();
        }
        mean_luma(&renderer.read_picture().unwrap(), 156..164, 116..124)
    };
    let [wall, reflection] =
        [Vec3::Z, Vec3::NEG_Z].map(|forward| luma_with(0.2, forward) / luma_with(1.0, forward));
    println!("the wall keeps {wall}, its reflection {reflection}");
    assert!(wall < 0.8 && (reflection - wall).abs() < 0.1);
    assert_no_complaints();
}

#[test]
fn a_probe_follows_a_lamp_that_changes_but_not_one_that_flickers() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = closed_room(true);
    scene.environment.sky_intensity = 0.0;
    scene.local_lights = vec![lamp(WorldPosition::new(0.0, 2.5, 0.0), 2.0)];
    draw(&mut renderer, &scene, 40);
    let white = renderer.read_picture().unwrap();
    let before = renderer.reflection_probe_counts().captures;
    for frame in 0..180_u32 {
        let flicker = if frame.is_multiple_of(4) { 1.3 } else { 0.9 };
        scene.local_lights[0].intensity = 2.0 * flicker;
        draw(&mut renderer, &scene, 1);
    }
    assert_eq!(renderer.reflection_probe_counts().captures, before);

    scene.local_lights[0].intensity = 2.0;
    scene.local_lights[0].color = Vec3::new(1.0, 0.05, 0.05);
    draw(&mut renderer, &scene, 80);
    let turned_red = renderer.read_picture().unwrap();
    assert_eq!(renderer.reflection_probe_counts().captures, before + 1);
    scene.reflection_probes[0].recapture_serial = 1;
    draw(&mut renderer, &scene, 10);
    let expected = renderer.read_picture().unwrap();
    assert!(mean_difference(&white, &expected) > 0.005);
    let difference = mean_difference(&turned_red, &expected);
    assert!(difference < 0.002, "{difference}");
}
