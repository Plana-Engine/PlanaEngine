use std::fs;

use plana_asset::format::SeaShoreArrival;
use plana_asset::sea_shore::{SeaShoreMap, SeaShoreSample};
use plana_cooker::sea_shore::{
    SeaShoreDescription, bake_sea_shore, cook_sea_shore_file, parse_description,
};
use plana_core::math::{Vec2, Vec3};

use crate::{ContentFolder, assert_near, quad, run_cooker, triangles_model};

const BEACH_SLOPE: f32 = 0.05;
const DESCRIPTION: SeaShoreDescription = SeaShoreDescription {
    terrain: String::new(),
    cell_size_m: 0.5,
    wave_direction_xz: Vec2::new(0.0, -1.0),
    lowest_level_m: 0.0,
    highest_level_m: 0.5,
    level_step_m: 0.5,
};

/// Falls toward +z and meets a sea of height 0 at z = 0.
fn beach() -> Vec<Vec3> {
    let corner = |x: f32, z: f32| Vec3::new(x, -z * BEACH_SLOPE, z);
    quad([
        corner(0.0, -20.0),
        corner(0.0, 180.0),
        corner(60.0, 180.0),
        corner(60.0, -20.0),
    ])
    .to_vec()
}

#[track_caller]
fn sample(map: &SeaShoreMap, x: f32, z: f32, sea_level_m: f32) -> SeaShoreSample {
    map.sample(Vec2::new(x, z), sea_level_m).unwrap()
}

#[test]
fn baked_waves_take_as_long_to_a_beach_as_long_waves_in_shallow_water() {
    let map = bake_sea_shore(&DESCRIPTION, &beach()).unwrap();
    assert_eq!(map.header.level_count, 2);
    let to_shore_sec = |depth_m: f32| 2.0 * (depth_m / 9.81).sqrt() / BEACH_SLOPE;
    // Counted from a place in the water, because the last centimeters of depth are finer than the cells.
    const NEAR_SHORE_Z: f32 = 3.0;
    let near_shore_sec = sample(&map, 30.0, NEAR_SHORE_Z, 0.0).arrival.time_sec;
    for z in [6.0, 20.0, 60.0, 120.0] {
        let SeaShoreSample {
            ground_height_m,
            arrival,
        } = sample(&map, 30.0, z, 0.0);
        assert_near(ground_height_m, -BEACH_SLOPE * z, 0.001);
        let expected_sec = to_shore_sec(BEACH_SLOPE * z) - to_shore_sec(BEACH_SLOPE * NEAR_SHORE_Z);
        assert_near(near_shore_sec - arrival.time_sec, expected_sec, 0.6);
        assert_near(arrival.travel_x, 0.0, 0.01);
        assert_near(arrival.travel_z, -1.0, 0.01);
        assert_near(arrival.beach_slope, BEACH_SLOPE, 0.002);
    }
    // Dry sand waits for the wave that ends at the shore below it.
    assert_near(sample(&map, 30.0, -8.0, 0.0).arrival.time_sec, 0.0, 0.6);
    // With the tide half a meter higher the shore is 10 m farther up.
    let later_sec = sample(&map, 30.0, -9.0, 0.5).arrival.time_sec
        - sample(&map, 30.0, 60.0, 0.5).arrival.time_sec;
    assert_near(later_sec, to_shore_sec(3.5) - to_shore_sec(0.05), 0.6);
}

#[test]
fn waves_turn_around_a_cape_and_get_weak_behind_it() {
    let mut triangles = beach();
    triangles.extend(quad([
        Vec3::new(0.0, 2.0, 40.0),
        Vec3::new(0.0, 2.0, 44.0),
        Vec3::new(40.0, 2.0, 44.0),
        Vec3::new(40.0, 2.0, 40.0),
    ]));
    let map = bake_sea_shore(&DESCRIPTION, &triangles).unwrap();
    let behind = sample(&map, 5.0, 39.0, 0.0).arrival;
    let beside = sample(&map, 55.0, 39.0, 0.0).arrival;
    let strength = |arrival: SeaShoreArrival| arrival.travel_x.hypot(arrival.travel_z);
    assert!(behind.time_sec > beside.time_sec + 3.0);
    assert!(behind.travel_x < 0.0);
    assert!(strength(behind) < 0.5);
    assert!(strength(beside) > 0.9);
}

#[test]
fn a_terrain_no_wave_gets_to_is_refused() {
    let seaward = SeaShoreDescription {
        wave_direction_xz: Vec2::new(0.0, 1.0),
        ..DESCRIPTION
    };
    assert!(bake_sea_shore(&seaward, &beach()).is_err());
    let incomplete = br#"{"terrain": "game://models/beach.gltf", "cell_size_m": 0.5}"#;
    assert!(parse_description(incomplete).is_err());
}

/// Of a cooked `beach`, which faces the other way.
fn shore(cell_size_m: f32) -> String {
    format!(
        r#"{{"terrain": "game://models/beach", "cell_size_m": {cell_size_m}, "wave_direction_xz": [0, 1],
            "lowest_level_m": 0, "highest_level_m": 0.5}}"#
    )
}

#[test]
fn a_shore_is_baked_again_only_when_its_file_or_terrain_changed() {
    const KEY: &str = "game://water/beach";
    let folder = ContentFolder::new();
    let file = folder.write("beach.shore.json", shore(2.0));
    let cook_terrain = |triangles: &[Vec3]| {
        let model = folder.write("beach.glb", triangles_model(triangles));
        folder.cook_model(&model, "game://models/beach");
    };
    let cook = |force| cook_sea_shore_file(&file, &folder.cooked(), Some(KEY), force).unwrap();

    cook_terrain(&beach());
    let first = cook(false);
    assert!(first.fresh.is_some());
    let again = cook(false);
    assert!(again.fresh.is_none());
    assert_eq!(again.cooked_path, first.cooked_path);
    assert!(cook(true).fresh.is_some());

    folder.write("beach.shore.json", shore(4.0));
    assert!(cook(false).fresh.is_some());
    assert!(cook(false).fresh.is_none());

    let higher: Vec<_> = beach()
        .iter()
        .map(|corner| corner + 0.1 * Vec3::Y)
        .collect();
    cook_terrain(&higher);
    assert!(cook(false).fresh.is_some());

    let manifest = folder.manifest();
    let cooked_path = manifest["assets"][KEY]["cooked_path"].as_str().unwrap();
    fs::remove_file(folder.path(cooked_path)).unwrap();
    assert!(cook(false).fresh.is_some());
}

#[test]
fn the_command_line_cooks_a_shore_and_then_finds_it_cooked() {
    let folder = ContentFolder::new();
    let model = folder.write("beach.glb", triangles_model(&beach()));
    folder.cook_model(&model, "game://models/beach");
    let file = folder.write("beach.shore.json", shore(2.0));
    let cooked = folder.cooked();
    let (input, output) = (file.to_str().unwrap(), cooked.to_str().unwrap());
    let args = [
        "--input",
        input,
        "--output",
        output,
        "--prefix",
        "game://water/beach",
    ];
    assert_eq!(run_cooker(&args), 0);
    assert_eq!(run_cooker(&args), 0);
    let in_json = [&args[..], &["--force", "--json"]].concat();
    assert_eq!(run_cooker(&in_json), 0);
    assert!(
        folder.manifest()["assets"]["game://water/beach"]["cooked_path"]
            .as_str()
            .is_some()
    );
}
