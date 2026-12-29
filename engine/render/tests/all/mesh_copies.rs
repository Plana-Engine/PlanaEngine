use std::sync::{Arc, MutexGuard};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::MaterialRecord;
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_core::math::{Mat4, Quat, Vec2, Vec3, WorldPosition};
use plana_render::camera::Projection;
use plana_render::scene::{MeshCopies, MeshCopy, MeshCopyGroup, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, ToneMapOperator};
use plana_render::soft_ground::PlantPush;
use plana_render::{Picture, Renderer};

use crate::pictures::{
    add_material, assert_no_complaints, engine_assets, open_renderer, solid_box,
};

const PLAIN: &str = "engine://test/plain";

fn boxed(center: Vec3, size: Vec3, material: &str) -> SceneObject {
    let [x, y, z] = center.to_array().map(f64::from);
    solid_box(WorldPosition::new(x, y, z), size, material)
}

fn copy(position: Vec3, visible_distance_m: f32) -> MeshCopy {
    MeshCopy {
        position,
        scale: 1.0,
        rotation: Quat::IDENTITY,
        visible_distance_m,
    }
}

/// Puts an object into the scene as often as there are copies.
fn add_copies(scene: &mut RenderScene, object: SceneObject, copies: Vec<MeshCopy>) {
    let group = MeshCopyGroup {
        copies: 0..copies.len() as u32,
        center: Vec3::ZERO,
        radius_m: 10.0,
        max_scale: 2.0,
    };
    let groups = vec![group];
    scene.mesh_copies = vec![Arc::new(MeshCopies { copies, groups })];
    scene.objects.push(SceneObject {
        copies: Some(0),
        ..object
    });
}

/// The camera looks north and a little down at a floor, with the sun behind it on the left.
fn floor() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 2.5, 6.0);
    scene.camera.forward = Vec3::new(0.0, -0.35, -1.0).normalize();
    scene.direction_to_sun = Vec3::new(-0.6, 1.0, 0.4).normalize();
    scene.environment.sun_intensity = 2.0;
    let post = &mut scene.post_process;
    post.auto_exposure_enabled = false;
    post.tone_mapper = ToneMapOperator::Neutral;
    post.anti_aliasing = AntiAliasingMode::None;
    post.ambient_occlusion.enabled = false;
    let size = Vec3::new(40.0, 0.1, 40.0);
    scene.objects = vec![boxed(Vec3::new(0.0, -0.05, 0.0), size, PLAIN)];
    scene
}

struct Stage {
    renderer: MutexGuard<'static, Renderer>,
    assets: AssetManager,
    _plain: Lease<Material>,
}

impl Stage {
    fn open() -> Option<Self> {
        let assets = engine_assets();
        Some(Self {
            renderer: open_renderer()?,
            _plain: add_material(&assets, PLAIN, MaterialRecord::default()),
            assets,
        })
    }
}

fn draw(stage: &mut Stage, scene: &RenderScene, frame_count: u32) -> Picture {
    let Stage {
        renderer, assets, ..
    } = stage;
    for _ in 0..frame_count {
        renderer.draw(scene, assets, (320, 240)).unwrap();
    }
    assert_no_complaints();
    renderer.read_picture().unwrap()
}

/// The share of pixels that differ by more than a rounding step.
fn differing_share(a: &Picture, b: &Picture) -> f64 {
    let reds = a.rgba8.iter().zip(&b.rgba8).step_by(4);
    let differing = reds.filter(|(a, b)| a.abs_diff(**b) > 2).count();
    differing as f64 / f64::from(a.width * a.height)
}

fn middle_red(picture: &Picture) -> i32 {
    let pixel = picture.height / 2 * picture.width + picture.width / 2;
    i32::from(picture.rgba8[pixel as usize * 4])
}

#[test]
fn copies_of_a_mesh_look_the_same_as_objects_of_their_own() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let turn = Quat::from_axis_angle(Vec3::Y, 0.5);
    let position = Vec3::new(0.4, 0.0, 0.3);
    let in_model = Mat4::from_scale_rotation_translation(
        Vec3::new(0.6, 1.6, 1.0),
        Quat::IDENTITY,
        Vec3::new(0.2, 0.8, 0.0),
    );
    let copies = vec![
        copy(Vec3::new(-1.8, 0.0, 0.0), 500.0),
        MeshCopy {
            scale: 1.5,
            rotation: Quat::from_axis_angle(Vec3::new(0.3, 1.0, 0.2).normalize(), 0.7),
            ..copy(Vec3::new(0.0, 0.0, -1.0), 500.0)
        },
        MeshCopy {
            scale: 0.6,
            rotation: Quat::from_axis_angle(Vec3::Y, 3.9),
            ..copy(Vec3::new(1.6, 0.0, 0.5), 500.0)
        },
    ];
    let shape = |position, rotation, scale| {
        let mut object = boxed(position, Vec3::splat(scale), PLAIN);
        object.placement.rotation = rotation;
        object.mesh_to_model = Some(in_model);
        object
    };
    let mut apart = floor();
    apart.objects.extend(copies.iter().map(|copy| {
        let center = position + turn * copy.position;
        shape(center, turn * copy.rotation, copy.scale)
    }));
    let mut together = floor();
    add_copies(&mut together, shape(position, turn, 1.0), copies);

    let empty = draw(&mut stage, &floor(), 3);
    let apart = draw(&mut stage, &apart, 3);
    let instances_apart = stage.renderer.frame_counts().instances;
    let together = draw(&mut stage, &together, 3);
    assert!(differing_share(&empty, &apart) > 0.05);
    let share = differing_share(&apart, &together);
    assert!(share < 0.001, "{share}");
    let counts = stage.renderer.frame_counts();
    assert_eq!(counts.mesh_copies, 3);
    assert_eq!(counts.instances, instances_apart - 2);
}

#[test]
fn copies_further_away_than_they_are_seen_are_not_drawn() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let mut draw_copies = |copies| {
        let mut scene = floor();
        let center = Vec3::new(0.0, 0.0, -30.0);
        add_copies(&mut scene, boxed(center, Vec3::splat(1.0), PLAIN), copies);
        let picture = draw(&mut stage, &scene, 3);
        (picture, stage.renderer.frame_counts().mesh_copies)
    };
    let seen = copy(Vec3::new(-1.0, 0.5, 0.0), 60.0);
    let (all, count) = draw_copies(vec![
        seen,
        copy(Vec3::new(1.0, 0.5, 0.0), 30.0),
        copy(Vec3::new(2.0, 0.5, 0.0), 20.0),
    ]);
    // The second one is near enough for its group, but has shrunk to nothing itself.
    assert_eq!(count, 2);
    let (only_seen, _) = draw_copies(vec![seen]);
    assert_eq!(differing_share(&all, &only_seen), 0.0);
}

#[test]
fn wind_bends_plants_from_the_root_up_and_their_shadows_with_them() {
    const PLANT: &str = "engine://test/plant";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let plant = MaterialRecord {
        wind_bend: 0.3,
        ..Default::default()
    };
    let _plant = add_material(&stage.assets, PLANT, plant);
    let windy = |speed_mps, material| {
        let mut scene = floor();
        scene.wind.velocity_mps = Vec2::new(speed_mps, 0.0);
        let mut pole = boxed(Vec3::ZERO, Vec3::splat(1.0), material);
        pole.mesh_to_model = Some(Mat4::from_scale_rotation_translation(
            Vec3::new(0.3, 2.0, 0.3),
            Quat::IDENTITY,
            Vec3::Y,
        ));
        add_copies(&mut scene, pole, vec![copy(Vec3::ZERO, 500.0)]);
        scene
    };
    let still = draw(&mut stage, &windy(0.0, PLANT), 3);
    let stiff = draw(&mut stage, &windy(10.0, PLAIN), 3);
    let bent = draw(&mut stage, &windy(10.0, PLANT), 3);
    assert_eq!(differing_share(&still, &stiff), 0.0);
    assert!(differing_share(&still, &bent) > 0.01);

    // The pole hides its shadow from the camera; without the pole in the picture only the shadow is left to change.
    let [still, bent] = [0.0, 10.0].map(|speed_mps| {
        let mut scene = windy(speed_mps, PLANT);
        scene.camera.world_origin = WorldPosition::new(1.2, 0.6, -0.8);
        scene.camera.forward = Vec3::new(0.05, -1.0, -0.05).normalize();
        scene.camera.up = Vec3::NEG_Z;
        draw(&mut stage, &scene, 3)
    });
    assert!(differing_share(&still, &bent) > 0.02);
}

#[test]
fn far_shadows_of_plants_lean_in_the_wind_but_do_not_flicker() {
    const LEAF: &str = "engine://test/leaf";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let leaf = MaterialRecord {
        wind_bend: 0.1,
        wind_flutter_m: 0.1,
        ..Default::default()
    };
    let _leaf = add_material(&stage.assets, LEAF, leaf);
    let mut draw_at = |speed_mps, time_sec, frame_count| {
        let mut scene = floor();
        scene.wind.velocity_mps = Vec2::new(speed_mps, 0.0);
        scene.wind.gustiness = 1.0;
        scene.wind.time_sec = time_sec;
        // Only the shadow is in the picture, and as far away as it gets.
        scene.camera.world_origin = WorldPosition::new(1.8, 5.0, -1.0);
        scene.camera.forward = Vec3::NEG_Y;
        scene.camera.up = Vec3::NEG_Z;
        scene.camera.projection = Projection::Perspective { fov_y_radians: 0.2 };
        scene.environment.shadow_max_distance_m = 7.0;
        let mut pole = boxed(Vec3::ZERO, Vec3::splat(1.0), LEAF);
        pole.mesh_to_model = Some(Mat4::from_scale_rotation_translation(
            Vec3::new(0.3, 2.0, 0.3),
            Quat::IDENTITY,
            Vec3::Y,
        ));
        add_copies(&mut scene, pole, vec![copy(Vec3::ZERO, 500.0)]);
        draw(&mut stage, &scene, frame_count)
    };
    let calm = draw_at(0.0, 0.0, 9);
    let windy = draw_at(10.0, 0.0, 9);
    assert!(differing_share(&calm, &windy) > 0.02);
    for step in 1..=3 {
        let later = draw_at(10.0, 0.13 * step as f32, 9);
        assert_eq!(differing_share(&windy, &later), 0.0);
    }
}

#[test]
fn plants_give_way_to_a_body_and_stand_up_again() {
    const PLANT: &str = "engine://test/reed";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let plant = MaterialRecord {
        wind_bend: 0.3,
        ..Default::default()
    };
    let _plant = add_material(&stage.assets, PLANT, plant);
    let mut draw_pushed = |material, age_sec| {
        let mut scene = floor();
        let mut pole = boxed(Vec3::ZERO, Vec3::splat(1.0), material);
        pole.mesh_to_model = Some(Mat4::from_scale_rotation_translation(
            Vec3::new(0.1, 1.6, 0.1),
            Quat::IDENTITY,
            0.8 * Vec3::Y,
        ));
        add_copies(&mut scene, pole, vec![copy(Vec3::ZERO, 500.0)]);
        let place = WorldPosition::new(-0.3, 0.0, 0.0);
        scene.plant_pushes = vec![PlantPush {
            from: place,
            to: place,
            velocity_mps: Vec3::X,
            half_width_m: 0.3,
            height_m: 1.8,
            age_sec,
        }];
        draw(&mut stage, &scene, 3)
    };
    let at_rest = draw_pushed(PLANT, 60.0);
    assert!(differing_share(&at_rest, &draw_pushed(PLANT, 0.0)) > 0.005);
    let stiff = [0.0, 60.0].map(|age_sec| draw_pushed(PLAIN, age_sec));
    assert_eq!(differing_share(&stiff[0], &stiff[1]), 0.0);
}

#[test]
fn sunlight_comes_through_a_leaf_from_behind() {
    const LEAF: &str = "engine://test/leaf";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let leaf = MaterialRecord {
        translucency: 0.8,
        ..Default::default()
    };
    let _leaf = add_material(&stage.assets, LEAF, leaf);
    let [leaf, plain] = [LEAF, PLAIN].map(|material| {
        let mut scene = floor();
        scene.direction_to_sun = Vec3::new(0.0, 0.5, -1.0).normalize();
        scene.environment.sky_intensity = 0.0;
        let center = Vec3::new(0.0, 1.0, 3.0);
        scene
            .objects
            .push(boxed(center, Vec3::new(2.0, 2.0, 0.001), material));
        middle_red(&draw(&mut stage, &scene, 3))
    });
    assert!(leaf > plain + 40, "{leaf}, {plain}");
}

/// The camera looks down at the floor under a roof, which is a copy or an object of its own.
fn under_roof(is_copy: bool) -> RenderScene {
    let mut scene = floor();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.0, 0.0);
    scene.camera.forward = Vec3::new(0.0, -1.0, -0.01).normalize();
    let roof = boxed(Vec3::new(0.0, 2.0, 0.0), Vec3::new(8.0, 0.1, 8.0), PLAIN);
    if is_copy {
        add_copies(&mut scene, roof, vec![copy(Vec3::ZERO, 500.0)]);
    } else {
        scene.objects.push(roof);
    }
    scene
}

#[test]
fn copies_throw_shadows_where_the_sun_is_ray_traced_too() {
    let Some(mut stage) = Stage::open().filter(|stage| stage.renderer.traces_rays()) else {
        return;
    };
    let [of_copy, of_object] = [true, false].map(|is_copy| {
        let mut scene = under_roof(is_copy);
        scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
        scene.post_process.ray_traced_shadows = true;
        scene.direction_to_sun = Vec3::Y;
        middle_red(&draw(&mut stage, &scene, 12))
    });
    assert!((of_copy - of_object).abs() <= 4, "{of_copy}, {of_object}");
}

#[test]
fn snow_falls_through_copies_onto_the_ground_but_not_through_a_roof() {
    const DARK: &str = "engine://test/dark";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let dark = MaterialRecord {
        base_color: [0.05, 0.05, 0.05, 1.0],
        ..Default::default()
    };
    let _dark = add_material(&stage.assets, DARK, dark);
    let [under_copy, under_object] = [true, false].map(|is_copy| {
        let mut scene = under_roof(is_copy);
        scene.weather.snow_cover = 1.0;
        scene.environment.sun_intensity = 0.0;
        scene.objects[0].material = Some(plana_core::string_id::StringId::new(DARK));
        middle_red(&draw(&mut stage, &scene, 12))
    });
    assert!(
        under_copy > under_object + 20,
        "{under_copy}, {under_object}"
    );
}
