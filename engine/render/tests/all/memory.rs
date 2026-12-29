//! How much memory of the graphics card pictures take.

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::TextureSlot;
use plana_asset::material::{Material, TexturePaths};
use plana_asset::texture::Texture;
use plana_core::asset_path::TexturePath;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_render::scene::{BuiltinMesh, Placement, RenderScene};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    assert_no_complaints, engine_assets, largest_difference, made_texture, object_of,
    open_renderer, sunlit_shapes,
};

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
    (picture, renderer.gpu().memory().unwrap().used_bytes)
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
            let ball = &mut scene.objects[1];
            let mut previous = ball.placement;
            previous.position = WorldPosition::new(-0.25, 0.5, 0.0);
            ball.previous_placement = Some(previous);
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

#[test]
fn a_sky_that_stays_the_same_gives_back_its_panorama_and_can_still_be_turned() {
    const PATH: &str = "engine://tests/large_sky";
    const SKY_SIZE: (u32, u32) = (2048, 1024);
    /// Without its smaller mips.
    const PANORAMA_BYTES: u64 = 2048 * 1024 * 4;
    /// 1024 texels, 8 bytes each, on 6 sides.
    const CUBE_BYTES: u64 = 6 * 1024 * 1024 * 8;
    /// More than it takes until nobody expects the sky to change.
    const FRAMES: u32 = 40;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    // Red in the west, blue in the east.
    let row = (0..SKY_SIZE.0).flat_map(|x| {
        let share = (x * 255 / SKY_SIZE.0) as u8;
        [255 - share, 40, share, 255]
    });
    let row: Vec<u8> = row.collect();
    let texels = row.repeat(SKY_SIZE.1 as usize);
    let _sky = assets.add_made(PATH, made_texture(SKY_SIZE.0, SKY_SIZE.1, vec![texels]));
    let mut scene = sunlit_shapes();
    scene.environment.sky_texture_path = Some(TexturePath::from_text(PATH));
    scene.camera.forward = Vec3::NEG_Z;

    let mut turned = scene.clone();
    turned.environment.sky_yaw_radians = 1.0;
    let (turned_at_first, _) = draw(&mut renderer, &assets, &turned);
    let (at_first, bytes_at_first) = draw(&mut renderer, &assets, &scene);
    for _ in 0..FRAMES {
        renderer.draw(&scene, &assets, SIZE).unwrap();
        renderer.end_frame(None).unwrap();
    }
    let (settled, settled_bytes) = draw(&mut renderer, &assets, &scene);
    assert_eq!(settled, at_first);
    assert!(
        settled_bytes + PANORAMA_BYTES + CUBE_BYTES <= bytes_at_first,
        "{bytes_at_first} to {settled_bytes} bytes"
    );

    let (turned_later, _) = draw(&mut renderer, &assets, &turned);
    assert_eq!(turned_later, turned_at_first);
    assert_ne!(turned_later, settled);
}

/// Four colors in squares of 4 texels, with all mips.
fn chequered(side: u32) -> Texture {
    let shade = |x: u32, y: u32| {
        let square = (x / 4 % 2, y / 4 % 2);
        [
            square.0 as f32 * 200.0,
            square.1 as f32 * 200.0,
            90.0,
            255.0,
        ]
    };
    let mut texels: Vec<_> = (0..side * side)
        .map(|texel| shade(texel % side, texel / side))
        .collect();
    let mut mips = Vec::new();
    let mut side = side as usize;
    loop {
        let bytes = texels
            .iter()
            .flat_map(|texel| texel.map(|value| value as u8));
        mips.push(bytes.collect());
        if side == 1 {
            break;
        }
        let half = side / 2;
        texels = (0..half * half)
            .map(|texel| texel / half * 2 * side + texel % half * 2)
            .map(|at| [at, at + 1, at + side, at + side + 1])
            .map(|four| std::array::from_fn(|c| four.iter().map(|&at| texels[at][c] / 4.0).sum()))
            .collect();
        side = half;
    }
    let side = 1 << (mips.len() - 1);
    made_texture(side, side, mips)
}

#[test]
fn a_texture_takes_the_memory_of_the_size_in_which_it_is_seen_and_looks_the_same() {
    const TEXTURE: &str = "engine://tests/large_chequers.png";
    const MATERIAL: &str = "engine://tests/large_chequers";
    const SIDE: u32 = 2048;
    /// Without its smaller mips.
    const TEXTURE_BYTES: u64 = 2048 * 2048 * 4;
    /// More than it takes until nobody expects the box to come back.
    const FRAMES: u32 = 80;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut textures = TexturePaths::default();
    textures[TextureSlot::Albedo] = Some(TEXTURE.to_owned());
    let material = Material {
        textures,
        ..Material::default()
    };
    let _in_use = (
        assets.add_made(TEXTURE, chequered(SIDE)),
        assets.add_made(MATERIAL, material),
    );
    let box_at = |z| {
        let mut scene = sunlit_shapes();
        scene.camera.forward = Vec3::NEG_Z;
        scene.post_process.anti_aliasing = AntiAliasingMode::None;
        let placement = Placement {
            position: scene.camera.world_origin + DVec3::new(0.0, 0.0, z),
            ..Placement::default()
        };
        scene.objects = vec![object_of(MATERIAL, BuiltinMesh::Box, placement)];
        scene
    };
    let (near, far) = (box_at(-0.9), box_at(-6.0));
    let settle = |renderer: &mut Renderer, scene: &RenderScene| {
        for _ in 0..FRAMES {
            renderer.draw(scene, &assets, SIZE).unwrap();
            renderer.end_frame(None).unwrap();
        }
        draw(renderer, &assets, scene)
    };

    let (far_with_few_mips, few_bytes) = settle(&mut renderer, &far);
    let (near_at_first, all_bytes) = settle(&mut renderer, &near);
    assert!(
        few_bytes + TEXTURE_BYTES <= all_bytes,
        "{few_bytes} to {all_bytes} bytes"
    );
    // Right after, while all mips are still there.
    let (far_with_all_mips, _) = draw(&mut renderer, &assets, &far);
    assert!(largest_difference(&far_with_few_mips, &far_with_all_mips) <= 1);

    let (_, few_bytes_again) = settle(&mut renderer, &far);
    assert!(few_bytes_again + TEXTURE_BYTES <= all_bytes);
    // It is sharp in the first frame that needs it.
    renderer.forget_last_frame();
    renderer.draw(&near, &assets, SIZE).unwrap();
    assert_eq!(renderer.read_picture().unwrap(), near_at_first);
}
