use plana_asset::texture::Texture;
use plana_core::asset_path::TexturePath;
use plana_core::math::{Vec3, WorldPosition};
use plana_render::scene::{BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject};
use plana_render::settings::AntiAliasingMode;
use plana_render::{Picture, Renderer};

use crate::pictures::{
    assert_no_complaints, engine_assets, made_texture, mean_difference, open_renderer, pixel,
};

const SIZE: (u32, u32) = (320, 180);

fn scene_with(mesh: BuiltinMesh, distance_m: f64) -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    let placement = Placement {
        position: WorldPosition::new(0.0, 0.0, -distance_m),
        ..Placement::default()
    };
    let shape = ObjectShape::Builtin {
        mesh,
        checker: false,
    };
    scene.objects = vec![SceneObject::new(1, shape, placement)];
    scene
}

#[test]
fn a_sky_texture_is_the_visible_sky_and_the_light_from_it_turned_by_its_yaw() {
    const PATH: &str = "engine://tests/four_color_sky";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // Red around -Z, green around +X, blue around +Z, yellow around -X.
    let colors = [
        [0, 0, 255, 255],
        [255, 255, 0, 255],
        [255, 0, 0, 255],
        [0, 255, 0, 255],
    ];
    let row = (0..64).flat_map(|x| colors[(x + 8) / 16 % 4]);
    let texels = std::iter::repeat_n(row, 32).flatten().collect();
    let assets = engine_assets();
    let _sky = assets.add_made(PATH, made_texture(64, 32, vec![texels]));

    // The side of the box that shows looks back at the camera, toward +Z.
    let mut scene = scene_with(BuiltinMesh::Box, 4.0);
    let mut draw = |scene: &RenderScene| {
        renderer.forget_last_frame();
        for _ in 0..2 {
            renderer.draw(scene, &assets, SIZE).unwrap();
        }
        assert_no_complaints();
        renderer.read_picture().unwrap()
    };
    let sky_and_box = |picture: &Picture| {
        let places = [SIZE.1 / 8, SIZE.1 / 2];
        places.map(|y| pixel(picture, SIZE.0 / 2, y).map(i32::from))
    };
    let gradient = draw(&scene);

    scene.environment.sky_texture_path = Some(TexturePath::from_text(PATH));
    let [sky, lit_box] = sky_and_box(&draw(&scene));
    assert!(sky[0] > sky[1].max(sky[2]) + 60, "{sky:?}");
    assert!(lit_box[2] > lit_box[0].max(lit_box[1]), "{lit_box:?}");

    // How finely the sky is kept does not change the light from it.
    let usual = scene.post_process.advanced.sky_panorama_cube_resolution;
    for resolution in [256, 2048] {
        scene.post_process.advanced.sky_panorama_cube_resolution = resolution;
        let [_, resized] = sky_and_box(&draw(&scene));
        let mut channels = resized.iter().zip(&lit_box);
        let is_same = channels.all(|(a, b)| a.abs_diff(*b) <= 2);
        assert!(is_same, "{resolution}: {resized:?} {lit_box:?}");
    }
    scene.post_process.advanced.sky_panorama_cube_resolution = usual;

    // A left turn brings what was on the right to the front and leaves yellow behind the camera.
    scene.environment.sky_yaw_radians = std::f32::consts::FRAC_PI_2;
    let [sky, lit_box] = sky_and_box(&draw(&scene));
    assert!(sky[1] > sky[0].max(sky[2]) + 60, "{sky:?}");
    assert!(lit_box[2] < lit_box[0].min(lit_box[1]), "{lit_box:?}");

    scene.environment.sky_texture_path = None;
    let difference = mean_difference(&draw(&scene), &gradient);
    assert!(difference < 0.002, "{difference}");
}

fn plain_sky(color: [u8; 4]) -> Texture {
    made_texture(64, 32, vec![color.repeat(64 * 32)])
}

/// Of the sky and of the light on the box.
#[track_caller]
fn check_brightest_channel(renderer: &Renderer, brightest: usize) {
    let picture = renderer.read_picture().unwrap();
    for y in [SIZE.1 / 8, SIZE.1 / 2] {
        let channels = pixel(&picture, SIZE.0 / 2, y);
        let others = channels[1].max(channels[2 - brightest]);
        assert!(
            channels[brightest] > others.saturating_add(30),
            "{y}: {channels:?}"
        );
    }
}

#[test]
fn a_changed_sky_texture_changes_the_visible_sky_and_the_light_from_it() {
    const PATH: &str = "engine://tests/changing_sky";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut scene = scene_with(BuiltinMesh::Box, 4.0);
    scene.environment.sky_texture_path = Some(TexturePath::from_text(PATH));
    for (color, brightest) in [([255, 0, 0, 255], 0), ([0, 0, 255, 255], 2)] {
        let _sky = assets.add_made(PATH, plain_sky(color));
        for _ in 0..3 {
            renderer.draw(&scene, &assets, SIZE).unwrap();
        }
        assert_no_complaints();
        check_brightest_channel(&renderer, brightest);
    }
}

#[test]
fn the_sky_texture_of_the_next_scene_replaces_that_of_the_scene_before() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut scene = scene_with(BuiltinMesh::Box, 4.0);
    for (path, color, brightest) in [
        ("engine://tests/red_sky", [255, 0, 0, 255], 0),
        ("engine://tests/blue_sky", [0, 0, 255, 255], 2),
    ] {
        // As at a change of the scene: the new texture may lie where the old one was.
        renderer.mark_assets_unused();
        renderer.free_unused_assets(&[]);
        let _sky = assets.add_made(path, plain_sky(color));
        scene.environment.sky_texture_path = Some(TexturePath::from_text(path));
        for _ in 0..3 {
            renderer.draw(&scene, &assets, SIZE).unwrap();
        }
        assert_no_complaints();
        check_brightest_channel(&renderer, brightest);
    }
}

#[test]
fn a_loading_scene_brings_its_sky_to_the_gpu_before_its_first_picture() {
    const FIRST: &str = "engine://tests/sky_of_the_first_scene";
    const NEXT: &str = "engine://tests/sky_of_the_next_scene";
    /// More than it takes until nobody expects the sky to change.
    const FRAMES: u32 = 40;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let _skies = [(FIRST, [255, 0, 0, 255]), (NEXT, [0, 0, 255, 255])]
        .map(|(path, color)| assets.add_made(path, plain_sky(color)));
    let mut scene = scene_with(BuiltinMesh::Box, 4.0);
    scene.environment.sky_texture_path = Some(TexturePath::from_text(FIRST));
    for _ in 0..FRAMES {
        renderer.draw(&scene, &assets, SIZE).unwrap();
    }

    scene.environment.sky_texture_path = Some(TexturePath::from_text(NEXT));
    let uploads = |renderer: &Renderer| renderer.asset_counts().uploads;
    let before = uploads(&renderer);
    while !renderer.prepare_assets(&scene, &assets).unwrap() {
        renderer.draw_ui_alone(&scene.ui, SIZE).unwrap();
    }
    renderer.draw_ui_alone(&scene.ui, SIZE).unwrap();
    assert_eq!(uploads(&renderer), before + 1);
    renderer.draw(&scene, &assets, SIZE).unwrap();
    assert_eq!(uploads(&renderer), before + 1);
    assert_no_complaints();
    check_brightest_channel(&renderer, 2);
}

/// Black but for a small bright patch behind the camera and above it, the same on the left and the right.
fn bright_patch_mip(level: u32) -> Vec<u8> {
    const WIDTH: u32 = 256;
    const HEIGHT: u32 = 128;
    let scale = 1 << level;
    // The average of the texels that this one covers, as the cooker makes it.
    let texel = |x: u32, y: u32| {
        let columns = (x * scale..(x + 1) * scale).filter(|x| !(4..WIDTH - 4).contains(x));
        let rows = (y * scale..(y + 1) * scale).filter(|y| (38..46).contains(y));
        let bright = columns.count() * rows.count();
        let value = (bright * 255 / (scale * scale) as usize) as u8;
        [value, value, value, 255]
    };
    let rows = 0..HEIGHT / scale;
    rows.flat_map(|y| (0..WIDTH / scale).flat_map(move |x| texel(x, y)))
        .collect()
}

#[test]
fn a_small_bright_patch_of_the_sky_lights_a_matte_ball_without_blotches() {
    const PATH: &str = "engine://tests/bright_patch_sky";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mips = (0..6).map(bright_patch_mip).collect();
    let _sky = assets.add_made(PATH, made_texture(256, 128, mips));
    let mut scene = scene_with(BuiltinMesh::Sphere, 2.0);
    scene.environment.sky_texture_path = Some(TexturePath::from_text(PATH));
    scene.environment.sky_intensity = 13.0;
    for _ in 0..4 {
        renderer.draw(&scene, &assets, SIZE).unwrap();
    }
    assert_no_complaints();
    let picture = renderer.read_picture().unwrap();
    let red = |x, y| pixel(&picture, x, y)[0];
    let (middle_x, middle_y) = (SIZE.0 / 2, SIZE.1 / 2);
    let center = red(middle_x, middle_y);
    assert!((60..220).contains(&center), "{center}");

    let half_ball = SIZE.1 / 6;
    let places = (middle_y - half_ball..middle_y + half_ball)
        .flat_map(|y| (1..half_ball).map(move |x| (x, y)));
    let differences = places.map(|(x, y)| red(middle_x - x, y).abs_diff(red(middle_x - 1 + x, y)));
    // Up to the samples of the rough reflection.
    let largest = differences.max().unwrap();
    assert!(largest <= 8, "{largest}");
}
