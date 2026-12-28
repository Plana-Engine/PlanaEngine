//! Toon characters seen from near: a girl, and a bust whose hair, eyes and skin are few triangles.

use std::ops::Range;

use plana_core::json::Json;
use plana_core::json_object;
use plana_playtest::drawn::DrawnScene;
use plana_render::Picture;
use plana_world::components::DepthOfField;

use plana_playtest::pictures::{mean_luma_of, pixels};

const CLOSE_UP: &str = "game://scenes/character_closeup.scene.json";
const GIRL: &str = "engine://models/vroid_sample_a/vroid_sample_a.vrm";
const BUST: &str = "engine://models/toon_test_kit/toon_test_kit.gltf";

fn list(values: &[f64]) -> Json {
    Json::from(values.iter().copied().map(Json::from).collect::<Vec<_>>())
}
fn at(position: [f64; 3]) -> Json {
    json_object! { "position": list(&position) }
}

/// Without blur, so that a pixel shows one thing.
fn open(size: (u32, u32), visualization: &str) -> Option<DrawnScene> {
    let mut scene = DrawnScene::open(CLOSE_UP, size)?;
    let camera = scene.named("ShowcaseCamera");
    scene.world.remove::<DepthOfField>(camera);
    scene.change_rendering(
        &json_object! { "anti_aliasing": "None", "visualization_mode": visualization },
    );
    Some(scene)
}

fn look_at_bust_from(scene: &mut DrawnScene, height_m: f64, z_m: f64) {
    let place = json_object! {
        "position": list(&[-0.42, height_m, z_m]), "rotation": list(&[0.0, -180.0, 0.0]),
    };
    scene.change("ShowcaseCamera", &json_object! { "Transform": place });
}

/// Changes the look of all toon surfaces.
fn change_toon(scene: &mut DrawnScene, fields: Json) {
    scene.change("SunAndIblSky", &json_object! { "Toon": fields });
}

fn draw_after(scene: &mut DrawnScene, ticks: u64) -> Picture {
    scene.frames(ticks);
    scene.draw()
}

fn count_pixels(
    picture: &Picture,
    columns: Range<u32>,
    rows: Range<u32>,
    is_counted: impl Fn([i32; 3]) -> bool,
) -> usize {
    let colors = pixels(picture, columns, rows).map(|color| color.map(i32::from));
    colors.filter(|color| is_counted(*color)).count()
}

#[test]
fn a_part_of_a_character_changes_with_its_material() {
    const SIZE: (u32, u32) = (320, 240);
    let Some(mut scene) = open(SIZE, "PartRole") else {
        return;
    };
    let count_hair = |scene: &mut DrawnScene| {
        let is_purple = |[red, green, blue]: [i32; 3]| blue > red + 15 && red > green + 30;
        count_pixels(&draw_after(scene, 3), 0..SIZE.0, 0..SIZE.1, is_purple)
    };
    let hair = count_hair(&mut scene);
    assert!(hair > 770, "{hair}");

    let paths = (0..17).map(|index| format!("{GIRL}/mat_{index}"));
    let of_hair: Vec<_> = paths
        .filter(|path| scene.material_look(path).unwrap()["role"].as_str() == Some("Hair"))
        .collect();
    assert_eq!(of_hair.len(), 4);
    for path in &of_hair {
        let cloth = json_object! { "role": "Cloth" };
        scene.change_material_look(path, &cloth).unwrap();
    }
    let changed = count_hair(&mut scene);
    assert!(changed < hair / 2, "{changed} {hair}");
    assert_eq!(scene.reset_material_looks(), of_hair.len());
    let reset = count_hair(&mut scene);
    assert!(reset > hair * 9 / 10, "{reset} {hair}");
}

#[test]
fn every_part_of_the_toon_look_can_be_seen_and_turned_off() {
    let Some(mut scene) = open((320, 240), "Lit") else {
        return;
    };
    scene.change_rendering(&json_object! { "auto_exposure_enabled": false });
    scene.frames(2);
    let mut before = scene.draw_settled_picture().unwrap();
    let is_repeated = scene.draw_settled_picture().unwrap() == before;
    assert!(is_repeated, "a settled picture depends on the world alone");
    for off in [
        json_object! { "outline.enabled": false },
        json_object! { "eyes_through_hair.enabled": false },
        json_object! { "rim.strength": 0.0 },
        json_object! { "bangs_shadow.enabled": false },
    ] {
        let name = off.to_compact_text();
        change_toon(&mut scene, off);
        let after = scene.draw_settled_picture().unwrap();
        assert!(after != before, "{name}");
        before = after;
    }
}

#[test]
fn hair_alone_throws_the_shadow_of_bangs_which_leaves_the_deepest_shade_as_it_is() {
    const COLUMNS: Range<u32> = 25..135;
    const ROWS: Range<u32> = 15..105;
    let Some(mut scene) = open((160, 120), "ToonShadow") else {
        return;
    };
    look_at_bust_from(&mut scene, 1.44, -0.38);
    let sun = json_object! { "rotation": list(&[-45.0, -145.0, 0.0]) };
    scene.change("SunAndIblSky", &json_object! { "Transform": sun });
    change_toon(
        &mut scene,
        json_object! { "bangs_shadow.offset_pixels": 12.0, "bangs_shadow.strength": 0.85 },
    );
    let count_shaded = |picture: &Picture| {
        let is_shaded = |[red, green, _]: [i32; 3]| red > 200 && red - green > 40;
        count_pixels(picture, COLUMNS, ROWS, is_shaded)
    };
    let shaded = count_shaded(&draw_after(&mut scene, 3));
    assert!(shaded >= 8, "{shaded}");

    // The same triangles as cloth throw none, while the girl still has hair.
    let bangs = format!("{BUST}/mat_2");
    let cloth = json_object! { "role": "Cloth" };
    scene.change_material_look(&bangs, &cloth).unwrap();
    assert_eq!(count_shaded(&draw_after(&mut scene, 3)), 0);
    assert!(scene.reset_material_look(&bangs));

    scene.change_rendering(&json_object! { "visualization_mode": "ToonRamp" });
    let with_bangs = scene.draw();
    change_toon(&mut scene, json_object! { "bangs_shadow.enabled": false });
    let without = scene.draw();
    let colors = |picture| pixels(picture, COLUMNS, ROWS).map(|color| color.map(i32::from));
    // Red is the first step of the shade, and blue the second.
    let deeper_changes: Vec<_> = colors(&with_bangs)
        .zip(colors(&without))
        .filter(|(with, without)| without[0] - with[0] > 30)
        .map(|(with, without)| (without[2] - with[2]).abs())
        .collect();
    assert!(deeper_changes.len() >= 8);
    assert!(deeper_changes.iter().all(|change| *change <= 1));
}

/// A thin plate before the eyes of the bust, made of one of its materials.
fn plate(material: u32, z_m: f64) -> Json {
    let material = format!("{BUST}/mat_{material}");
    let mesh = json_object! { "cast_shadows": false, "mesh_asset_path": "engine://primitives/box" };
    let place = json_object! {
        "position": list(&[-0.42, 1.434, z_m]), "scale": list(&[0.14, 0.05, 0.004]),
    };
    json_object! {
        "MaterialOverride": json_object! { "material_asset_path": material },
        "Mesh": mesh,
        "Transform": place,
    }
}

#[test]
fn eyes_show_through_hair_that_is_near_and_seen_from_the_front() {
    let Some(mut scene) = open((160, 120), "Unlit") else {
        return;
    };
    look_at_bust_from(&mut scene, 1.434, -0.34);
    scene.add("Hair", &plate(2, -0.128));
    change_toon(
        &mut scene,
        json_object! {
            "eyes_through_hair.enabled": true,
            "eyes_through_hair.horizontal_angle_deg": 70.0,
            "eyes_through_hair.vertical_angle_deg": 40.0,
            "eyes_through_hair.max_depth_m": 0.18,
            "eyes_through_hair.brow_opacity": 0.85,
            "eyes_through_hair.eye_opacity": 0.85,
        },
    );
    // The eyes are blue, and the hair is not.
    let blueness = |scene: &mut DrawnScene| {
        let picture = draw_after(scene, 2);
        let blue_over_red = pixels(&picture, 35..125, 40..80)
            .map(|[red, _, blue]| i32::from(blue) - i32::from(red));
        blue_over_red.max().unwrap().max(0)
    };
    let set_enabled = |scene: &mut DrawnScene, enabled: bool| {
        change_toon(scene, json_object! { "eyes_through_hair.enabled": enabled });
    };
    let with_eyes = blueness(&mut scene);
    set_enabled(&mut scene, false);
    let hair_alone = blueness(&mut scene);
    assert!(with_eyes > hair_alone + 18, "{with_eyes} {hair_alone}");
    set_enabled(&mut scene, true);
    let assert_hidden = |scene: &mut DrawnScene, why: &str| {
        let blueness = blueness(scene);
        assert!(
            blueness.abs_diff(hair_alone) <= 2,
            "{why}: {blueness} {hair_alone}"
        );
    };

    let skin = scene.add("Skin", &plate(0, -0.120));
    assert_hidden(&mut scene, "skin lies between the hair and the eyes");
    scene.world.despawn(skin);

    scene.change("Hair", &plate(2, -0.26));
    change_toon(
        &mut scene,
        json_object! { "eyes_through_hair.max_depth_m": 0.08 },
    );
    assert_hidden(&mut scene, "the hair is far before the eyes");
    scene.change("Hair", &plate(2, -0.128));
    change_toon(
        &mut scene,
        json_object! { "eyes_through_hair.max_depth_m": 0.18 },
    );

    let bowed = json_object! { "rotation": list(&[50.0, 0.0, 0.0]) };
    scene.change("ToonTestKitBust", &json_object! { "Transform": bowed });
    assert_hidden(&mut scene, "the head is bowed");
}

#[test]
fn lights_that_overlap_do_not_bleach_a_toon_surface() {
    let Some(mut scene) = open((160, 120), "Lit") else {
        return;
    };
    scene.change_rendering(&json_object! { "auto_exposure_enabled": false });
    let dark = json_object! {
        "DirectionalLight": json_object! { "illuminance_lux": 0.0 },
        "Environment": json_object! { "sky_luminance_nits": 0.0 },
    };
    scene.change("SunAndIblSky", &dark);
    let ball = json_object! {
        "MaterialOverride": json_object! { "material_asset_path": format!("{BUST}/mat_1") },
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/sphere" },
        "Transform": json_object! {
            "position": list(&[-0.42, 3.0, 0.0]), "scale": list(&[0.25, 0.25, 0.25]),
        },
    };
    scene.add("Ball", &ball);
    look_at_bust_from(&mut scene, 3.0, -0.75);
    let exposed = json_object! {
        "Exposure": json_object! { "ev100": 6.0 },
        "PostProcess": json_object! { "bloom.enabled": false },
    };
    scene.change("ShowcaseCamera", &exposed);
    for name in ["Left light", "Right light"] {
        let light = json_object! {
            "color": list(&[1.0, 0.85, 0.75]), "intensity_lm": 220.0, "range_m": 3.0,
        };
        let place = at([-0.42, 3.0, -0.55]);
        scene.add(
            name,
            &json_object! { "PointLight": light, "Transform": place },
        );
    }
    let mut ball_luma = |preserved: f64| {
        let light = json_object! {
            "light.max_ratio": 10.0, "light.local_value_preserve_blend": preserved,
        };
        change_toon(&mut scene, light);
        mean_luma_of(&draw_after(&mut scene, 3), 72..88, 52..68)
    };
    let (added, preserved) = (ball_luma(0.0), ball_luma(1.0));
    assert!(preserved > 0.05, "{preserved}");
    assert!(preserved < added * 0.88, "{preserved} {added}");
}

#[test]
fn an_expression_changes_the_face_that_is_drawn() {
    let Some(mut scene) = open((320, 240), "Lit") else {
        return;
    };
    scene.change_rendering(&json_object! { "auto_exposure_enabled": false });
    scene.change(
        "VrmHeroine",
        &json_object! { "Animator": json_object! { "playing": false } },
    );
    let mut face_with = |weight: f64| {
        let weights = json_object! {
            "happy_weight": weight, "aa_weight": weight, "blink_weight": weight, "relaxed_weight": 0.0,
        };
        scene.change("VrmHeroine", &json_object! { "Expression": weights });
        draw_after(&mut scene, 2)
    };
    let neutral = face_with(0.0);
    let still = face_with(0.0);
    let happy = face_with(1.0);
    let changed = |picture: &Picture| {
        let bytes = picture.rgba8.iter().zip(&neutral.rgba8);
        bytes.filter(|(a, b)| a.abs_diff(**b) > 8).count()
    };
    let (moved, smiled) = (changed(&still), changed(&happy));
    assert!(smiled > 2 * moved + 200, "{smiled} {moved}");
}
