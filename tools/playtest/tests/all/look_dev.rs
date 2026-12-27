//! The scenes of the engine that show how characters and materials look in the light of a day, a night and a room.

use std::path::Path;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_playtest::drawn::DrawnScene;
use plana_render::Picture;
use plana_world::components::{Camera, PointLight, Transform};

use plana_playtest::pictures::{assert_looks_like, mean_luma, mean_luma_of, pixel};

const SHOTS: [&str; 5] = [
    "Shot_Medium",
    "Shot_Full",
    "Shot_Face",
    "Shot_Feet",
    "Shot_Kit",
];
const MATERIAL_SHOTS: [&str; 4] = ["Shot_Wide", "Shot_Floor", "Shot_Metals", "Shot_Specials"];

fn scene_path(name: &str) -> String {
    format!("engine://scenes/lookdev_{name}.scene.json")
}

fn open(name: &str, size: (u32, u32)) -> Option<DrawnScene> {
    DrawnScene::open(&scene_path(name), size)
}

/// Looks through one of the cameras of the scene.
fn look_through(scene: &mut DrawnScene, shot: &str, shots: &[&str]) {
    for name in shots {
        let camera = json_object! { "IsActive": *name == shot };
        scene.change(name, &json_object! { "Camera": camera });
    }
}

#[test]
fn every_shot_is_neither_too_dark_nor_too_bright() {
    let Some(mut scene) = open("day", (160, 90)) else {
        return;
    };
    let scenes = [
        ("day", &SHOTS[..]),
        ("night", &SHOTS[..]),
        ("indoor", &SHOTS[..]),
        ("materials", &MATERIAL_SHOTS[..]),
    ];
    for (name, shots) in scenes {
        scene.load_scene(&scene_path(name)).unwrap();
        scene.ticks(2);
        let active = |shot: &&&str| scene.world.expect::<Camera>(scene.named(shot)).is_active;
        assert_eq!(shots.iter().filter(active).count(), 1, "{name}");
        for shot in shots {
            look_through(&mut scene, shot, shots);
            let luma = mean_luma(&scene.draw());
            assert!((0.04..0.85).contains(&luma), "{name} {shot}: {luma}");
        }
    }
}

#[test]
fn a_character_looks_as_it_was_reviewed() {
    for (name, shot, ticks, anti_aliasing, picture) in [
        (
            "day",
            "Shot_Medium",
            8,
            "None",
            "lookdev_day_medium_320x240.png",
        ),
        (
            "night",
            "Shot_Face",
            8,
            "None",
            "lookdev_night_face_320x240.png",
        ),
        (
            "day",
            "Shot_Medium",
            16,
            "Fxaa",
            "lookdev_day_medium_fxaa_320x240.png",
        ),
        (
            "day",
            "Shot_Medium",
            16,
            "Taa",
            "lookdev_day_medium_taa_320x240.png",
        ),
    ] {
        let Some(mut scene) = open(name, (320, 240)) else {
            return;
        };
        scene.change_rendering(&json_object! { "AntiAliasing": anti_aliasing });
        look_through(&mut scene, shot, &SHOTS);
        scene.ticks(ticks);
        let expected = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/pictures");
        assert_looks_like(&scene.draw(), &expected.join(picture));
    }
}

#[test]
fn the_same_light_has_about_the_same_brightness_in_every_look() {
    let Some(mut scene) = open("day", (320, 240)) else {
        return;
    };
    scene.ticks(4);
    let mut draw_with = |values: Json, ticks| {
        scene.change_rendering(&values);
        scene.ticks(ticks);
        let picture = scene.draw();
        let alphas = picture.rgba8.iter().skip(3).step_by(4);
        assert!(alphas.copied().all(|alpha| alpha == 255));
        picture
    };
    let without = draw_with(
        json_object! { "ToneMapper": "Aces", "AntiAliasing": "None", "AutoExposureEnabled": false },
        0,
    );
    for (mode, ticks) in [("Fxaa", 0), ("Taa", 3)] {
        let smoothed = draw_with(json_object! { "AntiAliasing": mode }, ticks);
        let change = mean_luma(&smoothed) - mean_luma(&without);
        assert!(change.abs() < 0.008, "{mode}: {change}");
    }
    let neutral = draw_with(
        json_object! { "ToneMapper": "Neutral", "AntiAliasing": "None" },
        0,
    );
    for mapper in ["Aces", "Agx", "AgxPunchy", "Gt", "Gt7", "TonyMcMapface"] {
        let mapped = draw_with(json_object! { "ToneMapper": mapper }, 0);
        assert!(mapped != neutral, "{mapper}");
        let change = mean_luma(&mapped) - mean_luma(&neutral);
        assert!(change.abs() < 0.16, "{mapper}: {change}");
    }
}

#[test]
fn a_light_below_a_floor_does_not_light_the_bumps_of_its_normal_map() {
    let Some(mut scene) = open("materials", (320, 180)) else {
        return;
    };
    scene.change_rendering(&json_object! { "AutoExposureEnabled": false });
    look_through(&mut scene, "Shot_Floor", &MATERIAL_SHOTS);
    let dark = json_object! { "IlluminanceLux": 0.0 };
    scene.change("SunAndSky", &json_object! { "DirectionalLight": dark });
    let lamp = scene.world.spawn("Lamp");
    // The bottom of the picture shows nothing but the wet tiles, which are at height 0.
    let mut floor_with_lamp_at = |height_m, intensity_lm| {
        let place = Transform {
            position: WorldPosition::new(1.5, height_m, -1.4),
            ..Transform::default()
        };
        let light = PointLight {
            intensity_lm,
            range_m: 6.0,
            ..PointLight::default()
        };
        scene.world.insert(lamp, place);
        scene.world.insert(lamp, light);
        scene.ticks(4);
        mean_luma_of(&scene.draw(), 0..320, 140..180)
    };
    let off = floor_with_lamp_at(-0.08, 0.0);
    let below = floor_with_lamp_at(-0.08, 400_000.0);
    let above = floor_with_lamp_at(0.08, 400_000.0);
    assert!(below < off + 0.004, "{below} {off}");
    assert!(above > off + 0.02, "{above} {off}");
}

/// How much the green of pixels side by side differs: a measure of fine detail.
fn detail(picture: &Picture) -> f64 {
    let steps = (0..picture.height).flat_map(|y| {
        (1..picture.width).map(move |x| {
            let [here, before] = [x, x - 1].map(|x| pixel(picture, x, y)[1]);
            f64::from(here.abs_diff(before))
        })
    });
    steps.sum()
}

#[test]
fn a_moving_view_keeps_its_detail_and_a_still_one_is_not_sharpened() {
    const FRAMES: i32 = 24;
    let Some(mut scene) = open("day", (320, 240)) else {
        return;
    };
    look_through(&mut scene, "Shot_Medium", &SHOTS);
    let camera = scene.named("Shot_Medium");
    let end = scene.world.expect::<Transform>(camera).clone();
    let mut detail_after = |sharpness: f64, meters_per_frame: f64| {
        scene.change_rendering(&json_object! {
            "AntiAliasing": "Taa", "AutoExposureEnabled": false,
            "Advanced.TaaMotionSharpenStrength": sharpness,
        });
        let mut last = None;
        for frame in 1 - FRAMES..=0 {
            let mut place = end.clone();
            place.position.x += meters_per_frame * f64::from(frame);
            scene.world.insert(camera, place);
            last = Some(scene.draw());
        }
        detail(&last.unwrap())
    };
    let still = detail_after(0.0, 0.0);
    let still_sharpened = detail_after(0.35, 0.0) / still;
    assert!((still_sharpened - 1.0).abs() < 0.01, "{still_sharpened}");
    let moving = detail_after(0.0, 0.004) / still;
    let moving_sharpened = detail_after(0.35, 0.004) / still;
    assert!(
        moving_sharpened > moving + 0.03,
        "{moving_sharpened} {moving}"
    );
    assert!(moving_sharpened < 1.1, "{moving_sharpened}");
}
