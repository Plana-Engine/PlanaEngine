use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{MaterialRecord, PartRole, ShadingModel, TextureSlot, toon_flag};
use plana_asset::material::{Material, TexturePaths};
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_core::reflect::NamedEnum;
use plana_render::camera::Projection;
use plana_render::scene::{
    BuiltinMesh, EyeLook, FaceFrame, LocalLight, LocalLightShape, ObjectShape, Placement,
    RenderScene, SceneObject, ShadingOverride, SpotLight,
};
use plana_render::settings::{AntiAliasingMode, ToneMapOperator};
use plana_render::{Picture, Renderer};

use crate::pictures::{
    MadeMaterial, assert_no_complaints, engine_assets, made_texture, mean_luma, object_of,
    open_renderer,
};

fn draw(
    renderer: &mut Renderer,
    assets: &AssetManager,
    scene: &RenderScene,
    size: (u32, u32),
) -> Picture {
    for _ in 0..3 {
        renderer.draw(scene, assets, size).unwrap();
    }
    assert_no_complaints();
    renderer.read_picture().unwrap()
}

fn plain_scene() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene
}

const BALL_SIZE: (u32, u32) = (160, 120);

/// A ball around the pixel (80, 60), 40 pixels wide.
fn ball_scene(material: &MadeMaterial) -> RenderScene {
    let mut scene = plain_scene();
    scene.camera.world_origin = WorldPosition::new(0.0, 0.0, 3.0);
    scene.camera.aspect_ratio = 160.0 / 120.0;
    scene.objects = vec![material.object(BuiltinMesh::Sphere, Placement::default())];
    scene
}

fn toon(part_role: PartRole) -> MaterialRecord {
    MaterialRecord {
        shading_model: ShadingModel::Toon,
        part_role,
        ..MaterialRecord::default()
    }
}

#[test]
fn sky_light_shapes_cloth_and_skin_but_not_hair_and_the_side_away_from_the_sun_is_dark() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut draw_ball = |record, to_sun: Option<Vec3>| {
        let material = MadeMaterial::new(&assets, record);
        let mut scene = ball_scene(&material);
        scene.post_process.tone_mapper = ToneMapOperator::Neutral;
        let shading = &mut scene.toon.shading;
        shading.rim.enabled = false;
        shading.hair_shine.strength = 0.0;
        shading.hair_shine.secondary_strength = 0.0;
        if let Some(to_sun) = to_sun {
            scene.direction_to_sun = to_sun;
            scene.environment.sun_intensity = 3.0;
        }
        scene.objects[0].tint_color = Vec4::new(0.5, 0.5, 0.5, 1.0);
        draw(&mut renderer, &assets, &scene, BALL_SIZE)
    };

    // How much brighter the top is than the bottom under a bright sky without a sun.
    let mut contrast = |part_role| {
        let picture = draw_ball(toon(part_role), None);
        mean_luma(&picture, 76..84, 45..49) / mean_luma(&picture, 76..84, 71..75)
    };
    let [cloth, skin, hair] = [PartRole::Cloth, PartRole::Skin, PartRole::Hair].map(&mut contrast);
    assert!(cloth > 1.1, "{cloth}");
    assert!(skin > 1.1, "{skin}");
    assert!(hair < 1.05, "{hair}");

    // VRoid characters have materials that never get dark by themselves.
    let always_lit = MaterialRecord {
        shading_shift: 1.0,
        ..toon(PartRole::Cloth)
    };
    let mut middle = |to_sun| mean_luma(&draw_ball(always_lit, Some(to_sun)), 76..84, 56..64);
    let (lit, dark) = (middle(Vec3::Z), middle(Vec3::NEG_Z));
    assert!(dark < lit * 0.7, "{dark} of {lit}");
}

/// What one sees through the fabric of a stocking, by how much it shows.
#[test]
fn a_stocking_shows_skin_in_the_middle_of_a_leg_and_its_own_color_at_the_sides() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut draw_stocking = |showing| {
        let fabric = MaterialRecord {
            base_color: [0.02, 0.02, 0.02, 1.0],
            skin_under_fabric: [0.8, 0.5, 0.4, showing],
            ..fabric()
        };
        let material = MadeMaterial::new(&assets, fabric);
        let scene = fabric_scene(&material, Vec3::Z);
        draw(&mut renderer, &assets, &scene, BALL_SIZE)
    };
    let (opaque, sheer) = (draw_stocking(0.0), draw_stocking(0.5));
    let middle = |picture| mean_luma(picture, 78..82, 58..62);
    let side = mean_luma(&sheer, 97..99, 58..62);
    assert!(middle(&sheer) > middle(&opaque) + 0.2);
    assert!(side < middle(&sheer) * 0.8, "{side}");
}

fn fabric() -> MaterialRecord {
    MaterialRecord {
        toon_params: [0.0, 0.0, 0.0, 1.0],
        ..toon(PartRole::Cloth)
    }
}

fn fabric_scene(material: &MadeMaterial, to_sun: Vec3) -> RenderScene {
    let mut scene = ball_scene(material);
    scene.direction_to_sun = to_sun.normalize();
    scene.environment.sun_intensity = 20.0;
    scene.toon.shading.rim.strength = 0.0;
    scene.toon.shading.shine.fabric_roughness_look_blend = 1.0;
    scene
}

/// The largest step of brightness between pixels side by side, as a share of the whole range.
fn steepest_step(picture: &Picture) -> f64 {
    let lumas: Vec<_> = (68..92)
        .map(|x| mean_luma(picture, x..x + 1, 59..61))
        .collect();
    let lowest = lumas.iter().copied().fold(f64::INFINITY, f64::min);
    let highest = lumas.iter().copied().fold(0.0, f64::max);
    assert!(highest > lowest + 0.05);
    let steps = lumas.windows(2).map(|pair| (pair[1] - pair[0]).abs());
    steps.fold(0.0, f64::max) / (highest - lowest)
}

#[test]
fn rough_cloth_has_a_softer_shade_edge_than_smooth_cloth() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut step = |roughness| {
        let cloth = MaterialRecord {
            base_color: [0.3, 0.3, 0.3, 1.0],
            roughness,
            toon_flags: toon_flag::FABRIC_SHEEN,
            ..fabric()
        };
        let material = MadeMaterial::new(&assets, cloth);
        let scene = fabric_scene(&material, Vec3::new(1.0, 0.0, 0.3));
        steepest_step(&draw(&mut renderer, &assets, &scene, BALL_SIZE))
    };
    let (smooth, rough) = (step(0.35), step(0.95));
    assert!(rough < smooth * 0.6, "{rough} of {smooth}");
}

fn linear_from_srgb(encoded: u8) -> f64 {
    let value = f64::from(encoded) / 255.0;
    if value <= 0.04045 {
        value / 12.92
    } else {
        ((value + 0.055) / 1.055).powf(2.4)
    }
}

#[test]
fn the_highlight_ring_of_hair_takes_half_of_the_hair_color() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut draw_hair = |shine| {
        let hair = MaterialRecord {
            toon_params: [0.0, 0.0, shine, 1.0],
            ..toon(PartRole::Hair)
        };
        let material = MadeMaterial::new(&assets, hair);
        let mut scene = ball_scene(&material);
        scene.post_process.tone_mapper = ToneMapOperator::Neutral;
        scene.toon.shading.hair_shine.strength = 1.0;
        scene.toon.shading.hair_shine.secondary_strength = 0.0;
        scene.objects[0].tint_color = Vec4::new(0.2, 0.0, 0.0, 1.0);
        draw(&mut renderer, &assets, &scene, BALL_SIZE)
    };
    let (without, with) = (draw_hair(0.0), draw_hair(1.0));
    let pixels = without.rgba8.chunks(4).zip(with.rgba8.chunks(4));
    // The red and the green light of the ring where it is brightest.
    let gains = pixels.map(|(before, after)| {
        [0, 1].map(|channel| linear_from_srgb(after[channel]) - linear_from_srgb(before[channel]))
    });
    let [red, green] = gains.max_by(|a, b| a[0].total_cmp(&b[0])).unwrap();
    assert!(red > 0.1, "{red}");
    assert!(green > red * 0.3 && green < red * 0.8, "{green} of {red}");
}

/// A square of an eye whose front is `distance_m` before the camera, on a face that looks at the camera.
fn face_part(material: &MadeMaterial, bottom: f64, size: f64, distance_m: f64) -> SceneObject {
    let placement = Placement {
        position: WorldPosition::new(0.0, bottom + size * 0.5, -distance_m - 0.001),
        scale: Vec3::new(size as f32, size as f32, 0.002),
        ..Placement::default()
    };
    SceneObject {
        face: Some(FaceFrame {
            center: WorldPosition::new(0.0, 0.0, -0.4),
            forward: Vec3::Z,
            right: Vec3::NEG_X,
            radius_m: 0.13,
            eye_look: EyeLook::default(),
        }),
        ..material.object(BuiltinMesh::Box, placement)
    }
}

#[test]
fn the_layers_of_an_eye_are_shaded_under_a_lid_only_and_keep_painted_black_and_highlights() {
    const PIXELS_PER_METER: f64 = 5000.0;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let make = |part_role, toon_flags| {
        let record = MaterialRecord {
            toon_flags,
            ..toon(part_role)
        };
        MadeMaterial::new(&assets, record)
    };
    let white = make(PartRole::Eye, 0);
    let highlight = make(PartRole::Eye, toon_flag::PAINTED_EYE_HIGHLIGHTS);
    let iris_flags = toon_flag::EYE_PARALLAX | toon_flag::PAINTED_EYE_HIGHLIGHTS;
    let iris = make(PartRole::Eye, iris_flags);
    let lid = make(PartRole::Face, 0);

    // Of a square of 2 mm around a place above the middle of the view.
    let mut luma_at = |parts: Vec<SceneObject>, height_m: f64| {
        let mut scene = plain_scene();
        scene.camera.aspect_ratio = 1.0;
        scene.camera.projection = Projection::Perspective {
            fov_y_radians: 0.16,
        };
        scene.direction_to_sun = Vec3::Z;
        scene.toon.shading.eyes.layers_blend = 1.0;
        scene.objects = parts;
        let picture = draw(&mut renderer, &assets, &scene, (240, 240));
        let row = (120.0 - height_m * PIXELS_PER_METER) as u32;
        mean_luma(&picture, 115..125, row - 5..row + 5)
    };
    let mut luma_under = |below: &MadeMaterial, above: &MadeMaterial| {
        let parts = vec![
            face_part(below, -0.02, 0.04, 0.300),
            face_part(above, 0.0, 0.02, 0.296),
        ];
        luma_at(parts, -0.003)
    };
    let under_lid = luma_under(&white, &lid);
    let under_iris = luma_under(&white, &iris);
    let highlight_under_lid = luma_under(&highlight, &lid);
    let open = luma_at(vec![face_part(&white, -0.02, 0.04, 0.300)], -0.003);
    assert!(under_lid < open * 0.9, "{under_lid} of {open}");
    for same in [under_iris, highlight_under_lid] {
        assert!((same - open).abs() < open * 0.02, "{same} of {open}");
    }

    let mut black_iris = face_part(&iris, -0.01, 0.02, 0.300);
    black_iris.tint_color = Vec4::new(0.001, 0.001, 0.001, 1.0);
    for height_m in [-0.008, 0.0, 0.008] {
        let luma = luma_at(vec![black_iris.clone()], height_m);
        assert!(luma < 0.03, "{luma} at {height_m} m");
    }
}

#[test]
fn an_ear_away_from_the_light_is_darker_than_the_shade_of_the_face() {
    const FACE: &str = "engine://made_face";
    const SHADE_MAP: &str = "engine://made_face_shade";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    // The angle of the light at which the whole ball falls into shade. The light comes from 40 degrees to the right.
    let mut draw_ball = |shade_from_deg: f32| {
        let shade = 0.5 - 0.5 * shade_from_deg.to_radians().cos();
        let texel = [(shade * 255.0).round() as u8; 4];
        let _map = assets.add_made(SHADE_MAP, made_texture(1, 1, vec![texel.to_vec()]));
        let mut textures = TexturePaths::default();
        textures[TextureSlot::FaceSdf] = Some(SHADE_MAP.to_owned());
        let face = Material {
            record: toon(PartRole::Face),
            textures,
            ..Material::default()
        };
        let _face = assets.add_made(FACE, face);
        let mut scene = plain_scene();
        scene.camera.world_origin = WorldPosition::new(0.0, 0.0, 3.0);
        scene.camera.aspect_ratio = 160.0 / 120.0;
        scene.direction_to_sun = Vec3::new(40_f32.to_radians().tan(), 0.0, 1.0).normalize();
        scene.environment.sun_intensity = 3.0;
        scene.toon.shading.rim.enabled = false;
        scene.objects = vec![SceneObject {
            face: Some(FaceFrame {
                center: WorldPosition::default(),
                forward: Vec3::Z,
                right: Vec3::NEG_X,
                radius_m: 0.5,
                eye_look: EyeLook::default(),
            }),
            tint_color: Vec4::new(0.3, 0.3, 0.3, 1.0),
            ..object_of(FACE, BuiltinMesh::Sphere, Placement::default())
        }];
        draw(&mut renderer, &assets, &scene, BALL_SIZE)
    };
    let [ear, cheek] = [20.0, 32.0].map(&mut draw_ball);
    let away = |picture| mean_luma(picture, 62..66, 57..63);
    let toward = |picture| mean_luma(picture, 84..92, 57..63);
    let [dark, shaded] = [&ear, &cheek].map(away);
    assert!(dark < shaded * 0.95, "{dark} of {shaded}");
    let [one, other] = [&ear, &cheek].map(toward);
    assert!((one - other).abs() < 0.01, "{one} {other}");
}

const BOXES_SIZE: (u32, u32) = (320, 240);

fn light_box(center: Vec3, size: Vec3, shading: ShadingOverride) -> SceneObject {
    let placement = Placement {
        position: WorldPosition::default() + center.as_dvec3(),
        scale: size,
        ..Placement::default()
    };
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    SceneObject {
        tint_color: Vec4::new(0.8, 0.8, 0.8, 1.0),
        shading,
        ..SceneObject::new(0, shape, placement)
    }
}

/// On the left a toon one, on the right a PBR one.
fn two_boxes() -> RenderScene {
    let mut scene = plain_scene();
    scene.camera.aspect_ratio = 320.0 / 240.0;
    scene.direction_to_sun = Vec3::new(0.0, 1.0, 1.0).normalize();
    let environment = &mut scene.environment;
    environment.sun_intensity = 3.2;
    environment.sky_zenith_color = Vec3::splat(0.3);
    environment.sky_horizon_color = Vec3::splat(0.3);
    environment.ground_color = Vec3::splat(0.3);
    let size = Vec3::new(0.8, 0.8, 0.2);
    scene.objects = vec![
        light_box(Vec3::new(-0.6, 0.0, -3.0), size, ShadingOverride::Toon),
        light_box(Vec3::new(0.6, 0.0, -3.0), size, ShadingOverride::LitPbr),
    ];
    scene
}

#[derive(Clone, Copy, Debug)]
struct BoxLumas {
    toon: f64,
    pbr: f64,
}

fn box_lumas(renderer: &mut Renderer, scene: &RenderScene) -> BoxLumas {
    let picture = draw(renderer, &engine_assets(), scene, BOXES_SIZE);
    BoxLumas {
        toon: mean_luma(&picture, 105..125, 110..130),
        pbr: mean_luma(&picture, 195..215, 110..130),
    }
}

#[test]
fn in_shade_a_toon_surface_is_as_bright_as_a_pbr_one_of_its_color() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = two_boxes();
    let sunlit = box_lumas(&mut renderer, &scene);
    let roof = light_box(
        Vec3::new(0.0, 3.0, 0.0),
        Vec3::new(8.0, 0.2, 8.0),
        ShadingOverride::LitPbr,
    );
    scene.objects.push(roof);
    let shaded = box_lumas(&mut renderer, &scene);
    assert!(shaded.pbr > 0.05, "{shaded:?}");
    assert!(shaded.toon < sunlit.toon * 0.8, "{shaded:?} {sunlit:?}");
    assert!(
        (shaded.toon - shaded.pbr).abs() < shaded.pbr * 0.1,
        "{shaded:?}"
    );
}

#[test]
fn the_brightest_toon_surface_stays_just_below_white() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = two_boxes();
    scene.environment.sun_intensity = 20.0;
    let normal = box_lumas(&mut renderer, &scene).toon;
    scene.post_process.exposure_compensation_ev = 1.5;
    let longer = box_lumas(&mut renderer, &scene).toon;
    assert!(normal > 0.5, "{normal}");
    assert!((longer - normal).abs() < normal * 0.02, "{longer} {normal}");

    let mut scene = two_boxes();
    scene.environment.sun_intensity = 2000.0;
    scene.environment.sun_color = Vec3::splat(1.0);
    scene.direction_to_sun = Vec3::new(0.0, 0.2, 1.0).normalize();
    scene.objects[0].tint_color = Vec4::splat(1.0);
    scene.toon.shading.shine.specular_strength = 0.0;
    scene.toon.shading.rim.strength = 0.0;
    for &(name, tone_mapper) in ToneMapOperator::ALL {
        scene.post_process.tone_mapper = tone_mapper;
        let toon = box_lumas(&mut renderer, &scene).toon * 255.0;
        assert!(toon > 249.0 && toon < 254.6, "{name}: {toon}");
    }
}

fn is_shadowed_by_others_only(renderer: &mut Renderer, mut scene: RenderScene) {
    const CHARACTER: u64 = 7;
    const OTHER_CHARACTER: u64 = 8;
    scene.objects[0].character_id = Some(CHARACTER);
    let open = box_lumas(renderer, &scene);
    // A thin plate over both boxes, less than half a meter from them along the light.
    let mut with_plate = |shading, character_id| {
        let mut covered = scene.clone();
        covered.objects.push(SceneObject {
            character_id,
            ..light_box(
                Vec3::new(0.0, 0.3, -2.6),
                Vec3::new(2.4, 0.02, 0.5),
                shading,
            )
        });
        box_lumas(renderer, &covered)
    };
    let own = [ShadingOverride::Toon, ShadingOverride::LitPbr]
        .map(|shading| with_plate(shading, Some(CHARACTER)));
    let others = [
        with_plate(ShadingOverride::LitPbr, None),
        with_plate(ShadingOverride::Toon, Some(OTHER_CHARACTER)),
    ];
    for covered in own {
        assert!(covered.toon > open.toon * 0.95, "{covered:?} {open:?}");
    }
    for covered in others {
        assert!(covered.toon < open.toon * 0.8, "{covered:?} {open:?}");
    }
    for covered in own.into_iter().chain(others) {
        assert!(covered.pbr < open.pbr * 0.8, "{covered:?} {open:?}");
    }
}

#[test]
fn only_others_throw_the_shadow_of_the_sun_on_a_character() {
    if let Some(mut renderer) = open_renderer() {
        is_shadowed_by_others_only(&mut renderer, two_boxes());
    }
}

#[test]
fn only_others_throw_the_shadow_of_a_key_light_on_a_character() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let shape = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.5,
        outer_cone_radians: 0.6,
        toon_key_light: true,
        ..SpotLight::default()
    });
    let mut scene = two_boxes();
    scene.environment.sun_intensity = 0.0;
    scene.local_lights.push(LocalLight {
        direction: Vec3::new(0.0, -1.0, -1.0).normalize(),
        range_m: 20.0,
        intensity: 60.0,
        cast_shadows: true,
        ..LocalLight::new(shape, WorldPosition::new(0.0, 4.0, 1.1))
    });
    is_shadowed_by_others_only(&mut renderer, scene);
}

#[test]
fn a_light_from_behind_draws_a_bright_rim_along_the_edge() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let material = MadeMaterial::new(&assets, toon(PartRole::Cloth));
    let mut draw_ball = |has_rim| {
        let mut scene = ball_scene(&material);
        scene.direction_to_sun = Vec3::new(0.3, 0.6, -1.0).normalize();
        scene.environment.sun_intensity = 3.0;
        scene.toon.shading.rim.enabled = has_rim;
        scene.objects[0].tint_color = Vec4::new(0.2, 0.2, 0.2, 1.0);
        draw(&mut renderer, &assets, &scene, BALL_SIZE)
    };
    let (with, without) = (draw_ball(true), draw_ball(false));
    let top_edge = |picture| mean_luma(picture, 76..84, 39..46);
    let middle = |picture| mean_luma(picture, 76..84, 56..64);
    assert!(top_edge(&with) > top_edge(&without) + 0.05);
    assert!((middle(&with) - middle(&without)).abs() < 0.02);
}
