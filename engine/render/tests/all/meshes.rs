use plana_asset::builtin_primitives::{CHECKER_MATERIAL_PATH, GRID_MATERIAL_PATH};
use plana_asset::format::{MaterialRecord, TextureSlot};
use plana_asset::material::{Material, TexturePaths};
use plana_core::math::{DVec3, Mat4, Quat, Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::camera::Projection;
use plana_render::scene::{BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::{AntiAliasingMode, VisualizationMode};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    assert_no_complaints, engine_assets, made_texture, mean_difference, mean_luma, object_of,
    open_renderer, sunlit_shapes,
};

fn draw(renderer: &mut Renderer, scene: &RenderScene, size: (u32, u32)) -> Picture {
    renderer.forget_last_frame();
    for _ in 0..3 {
        renderer.draw(scene, &engine_assets(), size).unwrap();
    }
    assert_no_complaints();
    renderer.read_picture().unwrap()
}

#[test]
fn a_mirrored_object_shows_its_outside() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // A box looks the same in a mirror.
    let placement = Placement {
        position: WorldPosition::new(0.0, 0.0, -4.0),
        scale: Vec3::splat(1.5),
        ..Placement::default()
    };
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    let plain = SceneObject::new(1, shape, placement);
    let mut mirrored_by_scale = plain.clone();
    mirrored_by_scale.placement.scale.x = -1.5;
    let mirrored = Mat4::from_scale_rotation_translation(
        Vec3::new(-1.0, 1.0, 1.0),
        Quat::IDENTITY,
        Vec3::ZERO,
    );
    let mirrored_by_node = SceneObject {
        mesh_to_model: Some(mirrored),
        ..plain.clone()
    };
    let mut mirrored_twice = mirrored_by_node.clone();
    mirrored_twice.placement.scale.x = -1.5;

    for mode in [
        VisualizationMode::SceneDepth,
        VisualizationMode::WorldNormal,
        VisualizationMode::Lit,
    ] {
        let mut draw_object = |object: &SceneObject| {
            let mut scene = RenderScene::default();
            scene.camera.world_origin = WorldPosition::default();
            scene.camera.forward = Vec3::NEG_Z;
            scene.environment.sun_intensity = 3.0;
            scene.post_process.anti_aliasing = AntiAliasingMode::None;
            scene.post_process.auto_exposure_enabled = false;
            scene.post_process.visualization_mode = mode;
            scene.objects = vec![object.clone()];
            draw(&mut renderer, &scene, (160, 120))
        };
        let expected = draw_object(&plain);
        for mirrored in [&mirrored_by_scale, &mirrored_by_node, &mirrored_twice] {
            let difference = mean_difference(&expected, &draw_object(mirrored));
            assert!(difference < 0.002, "{mode:?}: {difference}");
        }
    }
}

#[test]
fn an_orthographic_camera_draws_the_same_picture_from_any_distance() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut draw_from = |projection, back_m: f64| {
        let mut scene = sunlit_shapes();
        let forward = Vec3::new(-0.58, -0.57, -0.58).normalize();
        scene.camera.forward = forward;
        scene.camera.world_origin =
            WorldPosition::new(0.0, 0.5, 0.0) + forward.as_dvec3() * -back_m;
        scene.camera.projection = projection;
        draw(&mut renderer, &scene, (320, 180))
    };
    let perspective = Projection::Perspective {
        fov_y_radians: 55.0_f32.to_radians(),
    };
    let orthographic = |height_m| Projection::Orthographic { height_m };
    let moved = mean_difference(&draw_from(perspective, 10.0), &draw_from(perspective, 20.0));
    assert!(moved > 0.02, "{moved}");
    let near = draw_from(orthographic(8.0), 10.0);
    let moved = mean_difference(&near, &draw_from(orthographic(8.0), 20.0));
    assert!(moved < 0.004, "{moved}");
    let zoomed = mean_difference(&near, &draw_from(orthographic(16.0), 10.0));
    assert!(zoomed > 0.02, "{zoomed}");
}

const FLOOR_SIZE: (u32, u32) = (320, 180);

fn floor_scene(material: &str, size_m: f32, uv_scale: f32) -> RenderScene {
    let mut scene = sunlit_shapes();
    scene.objects.truncate(1);
    let floor = &mut scene.objects[0];
    floor.material = Some(StringId::new(material));
    floor.uv_scale = Vec2::splat(uv_scale);
    floor.placement.scale = Vec3::new(size_m, 1.0, size_m);
    scene
}

#[test]
fn the_squares_of_the_grid_material_keep_their_size_however_large_the_floor_is() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // Straight down from beside the world origin, so that a grid tied to the camera would show.
    let mut draw_floor = |material, size_m, uv_scale| {
        let mut scene = floor_scene(material, size_m, uv_scale);
        scene.camera.world_origin = WorldPosition::new(1.3, 6.0, 0.7);
        scene.camera.forward = Vec3::NEG_Y;
        scene.camera.up = Vec3::NEG_Z;
        draw(&mut renderer, &scene, FLOOR_SIZE)
    };
    // 24 m with 12 repeats of 8 squares are 4 squares for each meter.
    let checker = draw_floor(CHECKER_MATERIAL_PATH, 24.0, 12.0);
    let larger_checker = draw_floor(CHECKER_MATERIAL_PATH, 48.0, 12.0);
    let grid = draw_floor(GRID_MATERIAL_PATH, 24.0, 4.0);
    let coarser_grid = draw_floor(GRID_MATERIAL_PATH, 24.0, 2.0);
    let same = [
        draw_floor(GRID_MATERIAL_PATH, 48.0, 4.0),
        draw_floor(GRID_MATERIAL_PATH, 16.0, 4.0),
        checker.clone(),
    ];
    for picture in &same {
        let difference = mean_difference(&grid, picture);
        assert!(difference < 0.002, "{difference}");
    }
    for (one, other) in [(&checker, &larger_checker), (&grid, &coarser_grid)] {
        let difference = mean_difference(one, other);
        assert!(difference > 0.02, "{difference}");
    }
}

#[test]
fn the_grid_turns_with_its_object_and_keeps_both_axes_in_meters() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = floor_scene(GRID_MATERIAL_PATH, 24.0, 2.0);
    scene.post_process.visualization_mode = VisualizationMode::BaseColor;
    scene.camera.world_origin = WorldPosition::new(0.0, 6.0, 0.0);
    scene.camera.forward = Vec3::NEG_Y;
    scene.camera.up = Vec3::NEG_Z;
    let before = draw(&mut renderer, &scene, FLOOR_SIZE);
    let turn = Quat::from_axis_angle(Vec3::Y, 37.0_f32.to_radians());
    scene.objects[0].placement.rotation = turn;
    scene.objects[0].placement.scale = Vec3::new(48.0, 1.0, 16.0);
    scene.camera.up = turn * Vec3::NEG_Z;
    let after = draw(&mut renderer, &scene, FLOOR_SIZE);
    let difference = mean_difference(&before, &after);
    assert!(difference < 0.002, "{difference}");
}

#[test]
fn the_grid_material_looks_the_same_30_km_from_the_world_origin() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut draw_moved_by = |offset: DVec3| {
        let mut scene = floor_scene(GRID_MATERIAL_PATH, 400.0, 4.0);
        let turn = Quat::from_axis_angle(Vec3::Y, 30.0_f32.to_radians());
        scene.camera.world_origin = WorldPosition::new(0.37, 1.7, 0.61) + offset;
        scene.camera.forward = turn * Vec3::new(0.0, -0.21, -1.0).normalize();
        let floor = &mut scene.objects[0].placement;
        floor.position = floor.position + offset;
        draw(&mut renderer, &scene, FLOOR_SIZE)
    };
    let far = DVec3::new(30720.125, 0.0, -30720.0);
    let difference = mean_difference(&draw_moved_by(DVec3::ZERO), &draw_moved_by(far));
    assert!(difference < 0.0005, "{difference}");
}

#[test]
fn the_blue_of_a_detail_texture_changes_the_brightness_of_the_color() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut luma_with = |name: &str, detail: Option<u8>, detail_strength: f32| {
        let mut textures = TexturePaths::default();
        let texture_key = format!("engine://test/detail_{name}.png");
        let texture = detail.map(|blue| made_texture(1, 1, vec![vec![128, 128, blue, 255]]));
        textures[TextureSlot::Detail] = texture.is_some().then(|| texture_key.clone());
        let _texture_in_use = texture.map(|texture| assets.add_made(&texture_key, texture));
        let material_key = format!("engine://test/detail_{name}");
        let material = Material {
            record: MaterialRecord {
                base_color: [0.5, 0.5, 0.5, 1.0],
                detail_strength,
                ..MaterialRecord::default()
            },
            textures,
            ..Material::default()
        };
        let _material_in_use = assets.add_made(&material_key, material);
        let mut scene = sunlit_shapes();
        scene.camera.world_origin = WorldPosition::default();
        scene.camera.forward = Vec3::NEG_Z;
        scene.post_process.visualization_mode = VisualizationMode::BaseColor;
        let placement = Placement {
            position: WorldPosition::new(0.0, 0.0, -2.0),
            ..Placement::default()
        };
        scene.objects = vec![object_of(&material_key, BuiltinMesh::Box, placement)];
        renderer.forget_last_frame();
        for _ in 0..3 {
            renderer.draw(&scene, &assets, (160, 120)).unwrap();
        }
        assert_no_complaints();
        mean_luma(&renderer.read_picture().unwrap(), 70..90, 50..70)
    };
    let plain = luma_with("none", None, 1.0);
    assert!((luma_with("neutral", Some(128), 1.0) - plain).abs() < 0.005);
    assert!((luma_with("off", Some(64), 0.0) - plain).abs() < 0.005);
    let half = luma_with("half_strength", Some(64), 0.5);
    let dark = luma_with("dark", Some(64), 1.0);
    assert!(
        dark + 0.02 < half && half + 0.02 < plain,
        "{dark} {half} {plain}"
    );
}
