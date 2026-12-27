use std::f64::consts::{PI, TAU};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{AlphaMode, MaterialRecord};
use plana_asset::material::Material;
use plana_asset::water_flow::RiverBanks;
use plana_cooker::texture::cook_image_file;
use plana_core::asset_path::AssetPath;
use plana_core::error::{Error, Result};
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_platform::files::Files;
use plana_render::camera::Projection;
use plana_render::scene::{Decal, LocalLight, LocalLightShape, RenderScene, SpotLight};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality, ToneMapOperator};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    MadeMaterial, assert_draws, assert_looks_like, assert_no_complaints, engine_assets, mean_luma,
    open_renderer, sunlit_shapes,
};

#[test]
fn near_things_hide_the_sky_and_the_sun() {
    let mut scene = sunlit_shapes();
    scene.post_process.ambient_occlusion.enabled = true;
    scene.environment.contact_shadow_length_m = 0.2;
    assert_draws(&scene, "occlusion_and_contact_shadows.png");
}

#[test]
fn local_lights_of_every_kind_light_the_shapes() {
    let mut scene = sunlit_shapes();
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.1;
    let light = |shape, (x, y, z)| LocalLight::new(shape, WorldPosition::new(x, y, z));
    let rect = LocalLightShape::Rect {
        half_size_m: Vec2::new(0.8, 0.4),
        two_sided: false,
    };
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.3,
        outer_cone_radians: 0.5,
        ..Default::default()
    });
    scene.local_lights = vec![
        LocalLight {
            direction: Vec3::new(0.2, -0.3, 1.0),
            color: Vec3::new(0.5, 1.0, 0.6),
            intensity: 4.0,
            cast_shadows: true,
            ..light(rect, (-0.6, 0.9, -1.8))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.3, 0.8),
            intensity: 0.5,
            range_m: 2.0,
            source_area_m2: 0.02,
            ..light(LocalLightShape::Point, (0.9, 0.3, 0.9))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.6, 0.3),
            intensity: 3.0,
            cast_shadows: true,
            ..light(LocalLightShape::Point, (-1.4, 1.2, 0.8))
        },
        LocalLight {
            direction: Vec3::new(-0.7, -0.65, -0.6),
            color: Vec3::new(0.4, 0.6, 1.0),
            intensity: 12.0,
            cast_shadows: true,
            ..light(spot, (2.6, 2.4, 1.4))
        },
    ];
    assert_draws(&scene, "local_lights.png");
}

#[test]
fn decals_paint_and_wet_the_ground_and_the_shapes() {
    let mut scene = sunlit_shapes();
    let paint = Decal {
        position: WorldPosition::new(-0.9, 0.0, 0.6),
        right: Vec3::new(0.8, 0.0, 0.6),
        up: Vec3::new(0.6, 0.0, -0.8),
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.7, 0.4, 0.2),
        color: Vec3::new(0.1, 0.4, 0.9),
        opacity: 0.8,
        roughness: 0.2,
        roughness_blend: 1.0,
        sort_order: 1,
        ..Default::default()
    };
    let under = Decal {
        position: WorldPosition::new(-0.4, 0.0, 0.8),
        color: Vec3::new(0.9, 0.7, 0.1),
        opacity: 1.0,
        sort_order: 0,
        ..paint.clone()
    };
    let wet = Decal {
        position: WorldPosition::new(1.2, 0.5, 0.4),
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.9, 0.9, 0.8),
        opacity: 0.0,
        wetness_ratio: 1.0,
        ..Default::default()
    };
    scene.decals = vec![paint, under, wet];
    assert_draws(&scene, "decals.png");
}

#[test]
fn a_polished_ground_reflects_the_shapes() {
    let Some(mut renderer) = open_renderer().filter(|renderer| renderer.traces_rays()) else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.post_process.screen_reflections.quality = ScreenReflectionQuality::High;
    scene.post_process.screen_reflections.max_roughness = 1.0;
    scene.decals = vec![Decal {
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(5.0, 5.0, 0.1),
        color: Vec3::new(0.2, 0.2, 0.25),
        roughness: 0.1,
        roughness_blend: 1.0,
        ..Default::default()
    }];
    for _ in 0..16 {
        renderer.draw(&scene, &engine_assets(), (640, 360)).unwrap();
    }
    assert_looks_like(&renderer.read_picture().unwrap(), "screen_reflections.png");
    assert_no_complaints();
}

/// The engine's content in a folder where these images are cooked.
struct CookedImages(PathBuf);

impl CookedImages {
    fn new(folder: &str, images: &[&str]) -> Self {
        let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content");
        let folder = Path::new(env!("CARGO_TARGET_TMPDIR")).join(folder);
        for image in images {
            let key = format!("engine://{image}");
            cook_image_file(
                &content.join(image),
                &folder.join("cooked"),
                Some(&key),
                false,
                true,
            )
            .unwrap();
        }
        Self(folder)
    }
}

impl Files for CookedImages {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        std::fs::read(self.0.join(path)).map_err(|error| Error::invalid(format!("{path}: {error}")))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("the renderer writes no files")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

#[test]
fn textures_shape_lights_and_decals() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let [blinds, rings, scorch] = [
        "lights/cookies/window_blinds.png",
        "lights/ies/halo_rings.ies",
        "decals/scorch_mark.png",
    ];
    let assets = AssetManager::new(Arc::new(CookedImages::new(
        "textured_content",
        &[blinds, rings, scorch],
    )));
    assets.load_manifest("cooked/asset_manifest.json").unwrap();

    let mut scene = sunlit_shapes();
    scene.environment.sun_intensity = 0.3;
    scene.environment.sky_intensity = 0.2;
    let blinds = LocalLight {
        direction: Vec3::new(0.35, -0.8, -0.45),
        color: Vec3::new(1.0, 0.8, 0.5),
        intensity: 14.0,
        ..LocalLight::new(
            LocalLightShape::Spot(SpotLight {
                inner_cone_radians: 0.5,
                outer_cone_radians: 0.6,
                cookie_texture: Some(AssetPath::from_text(format!("engine://{blinds}"))),
                ..Default::default()
            }),
            WorldPosition::new(-1.2, 2.6, 1.6),
        )
    };
    let rings = LocalLight {
        direction: Vec3::new(0.0, -1.0, -0.1),
        color: Vec3::new(0.4, 0.7, 1.0),
        intensity: 14.0,
        ..LocalLight::new(
            LocalLightShape::Spot(SpotLight {
                inner_cone_radians: 0.7,
                outer_cone_radians: 0.8,
                light_profile: Some(AssetPath::from_text(format!("engine://{rings}"))),
                ..Default::default()
            }),
            WorldPosition::new(1.4, 2.8, 1.4),
        )
    };
    scene.local_lights = vec![blinds, rings];
    let on_the_ground = Decal {
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        ..Default::default()
    };
    let scorch = Decal {
        position: WorldPosition::new(-0.2, 0.0, 1.1),
        half_extents_m: Vec3::new(0.6, 0.6, 0.2),
        base_color_texture: Some(AssetPath::from_text(format!("engine://{scorch}"))),
        ..on_the_ground.clone()
    };
    let river = Decal {
        position: WorldPosition::new(1.0, 0.4, 0.2),
        half_extents_m: Vec3::new(1.0, 1.0, 0.5),
        opacity: 0.0,
        wetness_ratio: 1.0,
        banks: Some(Arc::new(RiverBanks {
            min_m: Vec3::ZERO,
            max_m: Vec3::ZERO,
            cell_count: [4, 2],
            wet_heights: vec![-1.0, -0.2, 0.3, 0.6, -1.0, -0.6, 0.0, 0.4],
        })),
        ..on_the_ground
    };
    scene.decals = vec![scorch, river];
    loop {
        renderer.draw(&scene, &assets, (320, 180)).unwrap();
        if !renderer.has_assets_left() {
            break;
        }
    }
    assert_looks_like(&renderer.read_picture().unwrap(), "textured_lights.png");
    assert_no_complaints();
}

const SMALL: (u32, u32) = (320, 240);

fn matte(gray: f32, roughness: f32) -> MaterialRecord {
    MaterialRecord {
        base_color: [gray, gray, gray, 1.0],
        roughness,
        ..Default::default()
    }
}

/// Without a sun, and without what changes the brightness from frame to frame.
fn dark_scene() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.aspect_ratio = SMALL.0 as f32 / SMALL.1 as f32;
    scene.environment.sky_intensity = 0.0;
    scene.post_process.auto_exposure_enabled = false;
    scene.post_process.tone_mapper = ToneMapOperator::Neutral;
    scene
}

fn draw(
    renderer: &mut Renderer,
    assets: &AssetManager,
    scene: &RenderScene,
    frame_count: u32,
) -> Picture {
    for _ in 0..frame_count {
        renderer.draw(scene, assets, SMALL).unwrap();
    }
    while renderer.has_assets_left() {
        renderer.draw(scene, assets, SMALL).unwrap();
    }
    renderer.read_picture().unwrap()
}

#[test]
fn occlusion_takes_less_light_from_a_bright_floor_than_from_a_dark_one() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    // The share of the light that is left on the floor right beside a low block.
    let mut light_left = |gray| {
        let material = MadeMaterial::new(&assets, matte(gray, 1.0));
        let mut scene = dark_scene();
        scene.camera.world_origin = WorldPosition::new(0.0, 2.0, 0.0);
        scene.camera.forward = -Vec3::UP;
        scene.camera.up = Vec3::FORWARD;
        scene.camera.projection = Projection::Orthographic { height_m: 1.5 };
        scene.environment.sky_intensity = 0.5;
        let floor = WorldPosition::new(0.0, -0.05, 0.0);
        let block = WorldPosition::new(-10.0, 0.15, 0.0);
        scene.objects = vec![
            material.solid_box(floor, Vec3::new(40.0, 0.1, 40.0)),
            material.solid_box(block, Vec3::new(20.0, 0.3, 40.0)),
        ];
        let [with, without] = [true, false].map(|occlusion| {
            scene.post_process.ambient_occlusion.enabled = occlusion;
            let picture = draw(&mut renderer, &assets, &scene, 32);
            mean_luma(&picture, 164..176, 0..240).powf(2.2)
        });
        with / without
    };
    let bright = light_left(0.9);
    let dark = light_left(0.2);
    assert!(dark < 0.8, "{dark}");
    assert!(bright < 1.0 && bright > dark + 0.05, "{bright}, {dark}");
    assert_no_complaints();
}

#[test]
fn a_wall_that_reaches_past_a_light_keeps_its_shadow() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let material = MadeMaterial::new(&assets, matte(0.75, 0.8));
    let mut scene = dark_scene();
    scene.camera.world_origin = WorldPosition::new(0.0, 2.6, -7.2);
    scene.camera.forward = Vec3::new(0.0, -0.3, 1.0).normalize();
    scene.objects = vec![
        material.solid_box(
            WorldPosition::new(0.0, -0.05, 0.0),
            Vec3::new(20.0, 0.1, 20.0),
        ),
        material.solid_box(WorldPosition::new(1.4, 2.0, 0.0), Vec3::new(0.1, 4.0, 8.0)),
    ];
    let mut light = LocalLight::new(LocalLightShape::Point, WorldPosition::new(1.8, 2.2, 0.0));
    light.intensity = 45.0;
    light.range_m = 10.0;
    let [shadowed, open] = [true, false].map(|cast_shadows| {
        light.cast_shadows = cast_shadows;
        scene.local_lights = vec![light.clone()];
        draw(&mut renderer, &assets, &scene, 8)
    });
    // The camera looks back, so the floor behind the wall is on the right.
    let behind = |picture| mean_luma(picture, 170..230, 130..200);
    assert!(behind(&open) > 0.1, "{}", behind(&open));
    assert!(behind(&shadowed) < behind(&open) * 0.5);
    assert_no_complaints();
}

#[test]
fn a_hundred_lights_all_shine() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let material = MadeMaterial::new(&assets, matte(0.75, 0.8));
    let mut scene = dark_scene();
    scene.camera.world_origin = WorldPosition::new(0.0, 10.0, 0.0);
    scene.camera.forward = -Vec3::UP;
    scene.camera.up = Vec3::FORWARD;
    scene.camera.projection = Projection::Orthographic { height_m: 10.0 };
    scene.objects = vec![material.solid_box(
        WorldPosition::new(0.0, -0.05, 0.0),
        Vec3::new(20.0, 0.1, 20.0),
    )];
    let grid = (0..10).flat_map(|row| (0..10).map(move |column| (column, row)));
    let light_at = |(column, row): (u32, u32)| LocalLight {
        range_m: 0.8,
        ..LocalLight::new(
            LocalLightShape::Point,
            WorldPosition::new(f64::from(column) - 4.5, 0.3, f64::from(row) - 4.5),
        )
    };
    scene.local_lights = grid.clone().map(light_at).collect();
    let picture = draw(&mut renderer, &assets, &scene, 4);
    for (column, row) in grid {
        let (x, y) = (52 + column * 24, 12 + row * 24);
        let light = mean_luma(&picture, x - 1..x + 1, y - 1..y + 1);
        assert!(light > 0.3, "{light} at {column}, {row}");
    }
    assert_no_complaints();
}

#[test]
fn a_light_profile_is_as_bright_on_the_axis_of_the_light_as_beside_it() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let rings = "lights/ies/halo_rings.ies";
    let assets = AssetManager::new(Arc::new(CookedImages::new("profile_content", &[rings])));
    assets.load_manifest("cooked/asset_manifest.json").unwrap();
    let material = MadeMaterial::new(&assets, matte(0.8, 0.8));

    // The camera sits in the light and looks along its axis at a wall.
    let mut scene = dark_scene();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::FORWARD;
    scene.camera.projection = Projection::Perspective {
        fov_y_radians: 8.0_f32.to_radians(),
    };
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.bloom.enabled = false;
    scene.objects = vec![material.solid_box(
        WorldPosition::new(0.0, 0.0, -5.5),
        Vec3::new(20.0, 20.0, 1.0),
    )];
    let spot = SpotLight {
        inner_cone_radians: 0.7,
        outer_cone_radians: 0.8,
        light_profile: Some(AssetPath::from_text(format!("engine://{rings}"))),
        ..Default::default()
    };
    scene.local_lights = vec![LocalLight {
        intensity: 40.0,
        range_m: 20.0,
        ..LocalLight::new(LocalLightShape::Spot(spot), WorldPosition::default())
    }];
    let picture = draw(&mut renderer, &assets, &scene, 4);
    let on_axis = mean_luma(&picture, 158..162, 118..122);
    let two_degrees_beside = mean_luma(&picture, 218..222, 118..122);
    assert!((0.1..0.95).contains(&two_degrees_beside));
    assert!(
        on_axis > two_degrees_beside * 0.97,
        "{on_axis}, {two_degrees_beside}"
    );
    assert_no_complaints();
}

#[test]
fn wet_ground_darkens_before_it_shines_and_standing_water_mirrors_the_sun() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let material = MadeMaterial::new(&assets, matte(0.3, 0.8));
    let mut scene = dark_scene();
    // The sun stands low in front of the camera, so the middle of the picture faces its mirror direction.
    let (rise, ahead) = 30.0_f32.to_radians().sin_cos();
    scene.direction_to_sun = Vec3::new(0.0, rise, -ahead);
    scene.camera.world_origin = WorldPosition::new(0.0, 1.5, 0.0);
    scene.camera.forward = Vec3::new(0.0, -rise, -ahead);
    scene.environment.sun_intensity = 2.54;
    scene.post_process.anti_aliasing = AntiAliasingMode::Fxaa;
    scene.post_process.tone_mapper = ToneMapOperator::default();
    scene.objects = vec![material.solid_box(
        WorldPosition::new(0.0, -0.05, 0.0),
        Vec3::new(40.0, 0.1, 40.0),
    )];
    scene.decals = vec![Decal {
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(20.0, 20.0, 0.5),
        opacity: 0.0,
        ..Default::default()
    }];
    let mut light_at = |wetness_ratio| {
        scene.decals[0].wetness_ratio = wetness_ratio;
        let picture = draw(&mut renderer, &assets, &scene, 4);
        let glare = mean_luma(&picture, 159..161, 119..121);
        let side = mean_luma(&picture, 19..21, 209..211);
        (glare, side)
    };
    let dry = light_at(0.0);
    assert!(dry.1 > 0.12 && dry.0 < 0.98, "{dry:?}");
    let mut drier = dry;
    for wetness_ratio in [0.2, 0.4, 0.7] {
        let damp = light_at(wetness_ratio);
        assert!(damp.0 < drier.0, "{damp:?}, {drier:?}");
        assert!(damp.1 < drier.1, "{damp:?}, {drier:?}");
        drier = damp;
    }
    let puddle = light_at(1.0);
    assert!(puddle.0 > dry.0, "{puddle:?}, {dry:?}");
    assert!(puddle.1 < dry.1, "{puddle:?}, {dry:?}");
    assert_no_complaints();
}

#[test]
fn a_decal_waits_for_its_texture() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut scene = sunlit_shapes();
    let without = draw(&mut renderer, &assets, &scene, 1);
    scene.decals = vec![Decal {
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(20.0, 20.0, 5.0),
        wetness_ratio: 1.0,
        base_color_texture: Some(AssetPath::from_text("engine://decals/missing.png")),
        ..Default::default()
    }];
    let waiting = draw(&mut renderer, &assets, &scene, 1);
    assert_eq!(waiting.rgba8, without.rgba8);
    scene.decals[0].base_color_texture = None;
    let shown = draw(&mut renderer, &assets, &scene, 1);
    assert_ne!(shown.rgba8, without.rgba8);
    assert_no_complaints();
}

/// The share of an even light that GGX microfacets of roughness 1 reflect once: the height-correlated Smith form and
/// Schlick's Fresnel, summed over the hemisphere. At roughness 1 the facets point everywhere alike (D = 1 / pi).
fn reflected_once_at_full_roughness(reflectance: f64, n_dot_v: f64) -> f64 {
    const STEPS: u32 = 400;
    let view_x = (1.0 - n_dot_v * n_dot_v).sqrt();
    let middle = |step: u32| (f64::from(step) + 0.5) / f64::from(STEPS);
    let from_height = |n_dot_l: f64| {
        let light_radius = (1.0 - n_dot_l * n_dot_l).sqrt();
        let reflected = |column| {
            let azimuth = TAU * middle(column);
            let v_dot_l = view_x * light_radius * azimuth.cos() + n_dot_v * n_dot_l;
            let v_dot_h = f64::midpoint(1.0, v_dot_l).sqrt();
            let fresnel = reflectance + (1.0 - reflectance) * (1.0 - v_dot_h).powi(5);
            let visibility = 0.5 / (n_dot_l + n_dot_v);
            fresnel * visibility * n_dot_l / PI
        };
        (0..STEPS).map(reflected).sum::<f64>()
    };
    let sum: f64 = (0..STEPS).map(|row| from_height(middle(row))).sum();
    sum * TAU / f64::from(STEPS * STEPS)
}

#[test]
fn a_rough_metal_seen_at_a_shallow_angle_reflects_as_much_sky_as_its_microfacets_do() {
    const REFLECTANCE: f32 = 0.3;
    const N_DOT_V: f32 = 0.1;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let metal = MaterialRecord {
        metallic: 1.0,
        roughness: 1.0,
        ..Default::default()
    };
    let assets = engine_assets();
    let metal = MadeMaterial::new(&assets, metal);
    let mut scene = dark_scene();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.0, 0.0);
    scene.camera.forward = Vec3::new(0.0, -N_DOT_V, -(1.0 - N_DOT_V * N_DOT_V).sqrt());
    scene.camera.projection = Projection::Perspective {
        fov_y_radians: 5.0_f32.to_radians(),
    };
    scene.environment.sky_intensity = 1.0;
    let floor = WorldPosition::new(0.0, -0.5, 0.0);
    scene.objects = vec![metal.solid_box(floor, Vec3::new(200.0, 1.0, 200.0))];
    let mut luma_of = |reflectance, compensation_ev| {
        scene.objects[0].tint_color = Vec3::splat(reflectance).extend(1.0);
        scene.post_process.exposure_compensation_ev = compensation_ev;
        let picture = draw(&mut renderer, &assets, &scene, 3);
        mean_luma(&picture, 156..164, 116..124)
    };
    let floor = luma_of(REFLECTANCE, 0.0);
    assert!(floor > 0.2 && floor < 0.8, "{floor}");
    // White metal reflects everything, so the exposure that shows it as bright as the floor tells the floor's share.
    let (mut dark_ev, mut bright_ev) = (-4.0, 0.0);
    for _ in 0..10 {
        let middle_ev = f32::midpoint(dark_ev, bright_ev);
        if luma_of(1.0, middle_ev) < floor {
            dark_ev = middle_ev;
        } else {
            bright_ev = middle_ev;
        }
    }
    let reflected = f64::from(f32::midpoint(dark_ev, bright_ev)).exp2();
    let once = reflected_once_at_full_roughness(REFLECTANCE.into(), N_DOT_V.into());
    // Light that bounces between the facets first adds a little.
    assert!(
        reflected > once * 0.98 && reflected < once * 1.15,
        "{reflected}, {once}"
    );
    assert_no_complaints();
}

#[test]
fn the_floor_shows_through_shallow_water() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let water = Material {
        record: MaterialRecord {
            alpha_mode: AlphaMode::Blend,
            ..matte(0.02, 0.2)
        },
        custom_shader: Some("engine://shaders/RiverWater.slang".to_owned()),
        ..Material::default()
    };
    let _water = assets.add_made("engine://test/water", water);
    let mut luma_over = |gray| {
        let floor = MadeMaterial::new(&assets, matte(gray, 1.0));
        let mut scene = dark_scene();
        scene.environment.sky_intensity = 1.0;
        scene.camera.world_origin = WorldPosition::new(0.0, 1.0, 0.0);
        scene.camera.forward = -Vec3::UP;
        scene.camera.up = Vec3::FORWARD;
        let size = Vec3::new(20.0, 0.1, 20.0);
        let mut water = floor.solid_box(WorldPosition::new(0.0, 0.1, 0.0), size);
        water.material = Some(StringId::new("engine://test/water"));
        scene.objects = vec![
            floor.solid_box(WorldPosition::new(0.0, -0.05, 0.0), size),
            water,
        ];
        let picture = draw(&mut renderer, &assets, &scene, 2);
        mean_luma(&picture, 0..SMALL.0, 0..SMALL.1)
    };
    let (white, black) = (luma_over(0.9), luma_over(0.02));
    println!("water over white {white}, over black {black}");
    assert!(white > black * 1.5);
    assert_no_complaints();
}
