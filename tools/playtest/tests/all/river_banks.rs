use plana_asset::format::{AssetKind, WaterFlowCell, WaterFlowHeader};
use plana_asset::water_flow::WaterFlowMap;
use plana_cooker::files::write_cooked_asset;
use plana_cooker::water_flow::pack;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_playtest::drawn::DrawnScene;

use crate::pictures::pixel;

/// 8 m by 8 m of water around the origin, up to a height of 0.25 m.
fn still_river() -> WaterFlowMap {
    let water = WaterFlowCell {
        surface_height_m: 0.25,
        depth_m: 0.15,
        ..WaterFlowCell::default()
    };
    WaterFlowMap {
        header: WaterFlowHeader {
            cell_count_x: 8,
            cell_count_z: 8,
            cell_size_m: 1.0,
            min_x_m: -4.0,
            min_z_m: -4.0,
            ..WaterFlowHeader::default()
        },
        cells: vec![water; 64],
    }
}

#[test]
fn what_stands_in_a_river_is_dark_up_to_the_water() {
    const FLOW: &str = "game://water/still";
    const SIZE: (u32, u32) = (320, 240);
    let content = tempfile::tempdir().unwrap();
    let flow = pack(&still_river(), Uuid::default()).unwrap();
    let cooked = content.path().join("cooked");
    write_cooked_asset(&cooked, FLOW, AssetKind::WaterFlow, &flow, true).unwrap();
    let scene = DrawnScene::open_in(
        content.path(),
        "engine://scenes/default_sandbox.scene.json",
        SIZE,
    );
    let Some(mut scene) = scene else {
        return;
    };
    scene.change_rendering(&json_object! { "AutoExposureEnabled": false });
    // Far above everything else.
    let at = |[y, z]: [f64; 2]| {
        let position = [0.0, y, z].map(Json::from).to_vec();
        let rotation = [0.0; 3].map(Json::from).to_vec();
        json_object! { "Position": position, "Rotation": rotation }
    };
    let camera = json_object! {
        "Transform": at([50.55, 2.5]), "Projection": json_object! { "FovYDeg": 40.0 },
    };
    scene.change("MainCamera", &camera);
    let stone = json_object! {
        "Transform": at([50.5, 0.0]),
        "Mesh": json_object! { "MeshAssetPath": "engine://primitives/box" },
        // Smooth surfaces soak up no water.
        "MaterialOverride": json_object! { "MaterialAssetPath": "engine://materials/default" },
    };
    scene.add("Stone", &stone);
    let river = json_object! { "Transform": at([50.0, 0.0]), "River": Json::object() };
    scene.add("River", &river);

    // The front of the stone 0.2 m and 0.9 m above its foot.
    let stone_brightness = |scene: &mut DrawnScene| {
        scene.ticks(3);
        let picture = scene.draw();
        [74, 26].map(|percent| i32::from(pixel(&picture, SIZE.0 / 2, SIZE.1 * percent / 100)[1]))
    };
    let [dry_foot, dry_top] = stone_brightness(&mut scene);
    let flow = json_object! { "Flow": FLOW };
    scene.change("River", &json_object! { "River": flow });
    let [wet_foot, wet_top] = stone_brightness(&mut scene);
    assert!(wet_foot < dry_foot - 15, "{wet_foot} {dry_foot}");
    assert!((wet_top - dry_top).abs() <= 2, "{wet_top} {dry_top}");
}
