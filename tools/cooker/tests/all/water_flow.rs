use std::fs;
use std::mem::offset_of;

use plana_asset::format::{ContainerHeader, SCHEMA_VERSION};
use plana_asset::mesh::Mesh;
use plana_asset::water_flow::{WaterFlowMap, WaterFlowSample};
use plana_cooker::water_flow::{
    WaterFlowDescription, bake_water_flow, cook_water_flow_file, parse_description,
};
use plana_cooker::water_simulation::WaterSource;
use plana_cooker::water_surface::spread_foam;
use plana_core::math::{Vec2, Vec3};

use crate::{ContentFolder, assert_near, quad, run_cooker, triangles_model};

/// A channel 3 m wide that falls from z = 0 to z = 10, closed at its head and on both sides, with a block in the middle.
pub fn channel() -> Vec<Vec3> {
    let plate = |[low_x, low_z]: [f32; 2], [high_x, high_z]: [f32; 2], height_m| {
        quad([
            Vec3::new(low_x, height_m, low_z),
            Vec3::new(low_x, height_m, high_z),
            Vec3::new(high_x, height_m, high_z),
            Vec3::new(high_x, height_m, low_z),
        ])
    };
    let bed = quad([
        Vec3::new(0.0, 0.5, 0.0),
        Vec3::new(0.0, 0.0, 10.0),
        Vec3::new(4.0, 0.0, 10.0),
        Vec3::new(4.0, 0.5, 0.0),
    ]);
    [
        bed,
        plate([0.0, 0.0], [0.5, 10.0], 3.0),
        plate([3.5, 0.0], [4.0, 10.0], 3.0),
        plate([0.0, 0.0], [4.0, 0.5], 3.0),
        plate([1.5, 4.0], [2.5, 5.0], 2.0),
    ]
    .concat()
}

/// A cooked model faces the other way than its glTF, so the head of the channel is at -Z.
pub const CHANNEL_WATER: &str = r#"{"terrain": "game://models/channel", "cell_size_m": 0.25,
    "sources": [{"position_xz_m": [-2.0, -1.5], "radius_m": 0.8, "flow_cubic_m_per_sec": 0.6}]}"#;

fn sample(map: &WaterFlowMap, x: f32, z: f32) -> Option<WaterFlowSample> {
    map.sample(Vec2::new(x, z))
}

#[test]
fn a_baked_river_runs_down_its_channel_and_around_a_rock() {
    let description = WaterFlowDescription {
        cell_size_m: 0.25,
        sources: vec![WaterSource {
            position_xz_m: Vec2::new(2.0, 1.5),
            radius_m: 0.8,
            flow_cubic_m_per_sec: 0.6,
        }],
        ..WaterFlowDescription::default()
    };
    let map = bake_water_flow(&description, &channel()).unwrap().map;
    assert_eq!([map.header.cell_count_x, map.header.cell_count_z], [16, 40]);

    let downstream = sample(&map, 2.0, 8.0).unwrap();
    assert!(downstream.velocity_xz_mps.y > 0.3);
    assert_near(downstream.surface_height_m, 0.1 + downstream.depth_m, 0.02);
    let beside_rock = sample(&map, 1.0, 4.5).unwrap();
    let behind_rock = sample(&map, 2.0, 5.3).unwrap();
    assert!(beside_rock.velocity_xz_mps.y > 2.0 * behind_rock.velocity_xz_mps.y.abs());

    for cell in &map.cells {
        assert!((0.0..=1.0).contains(&cell.foam));
        assert!(cell.depth_m > 0.0 || cell.foam == 0.0);
    }
    assert!(map.cells.iter().any(|cell| cell.foam > 0.1)); // around the rock

    assert!(sample(&map, 2.0, 4.5).is_none()); // on the rock
    assert!(sample(&map, 0.25, 8.0).is_none()); // on the bank
    assert!(sample(&map, 2.0, 11.0).is_none());
    assert!(sample(&map, -1.0, 8.0).is_none());
}

#[test]
fn a_water_file_is_baked_over_a_cooked_terrain_model() {
    const KEY: &str = "game://water/channel";
    let folder = ContentFolder::new();
    let water = folder.write("channel.water.json", CHANNEL_WATER);
    let cooked = folder.cooked();
    let args = [
        "--input",
        water.to_str().unwrap(),
        "--output",
        cooked.to_str().unwrap(),
        "--prefix",
        KEY,
    ];
    assert_eq!(run_cooker(&args), 1); // the terrain is not cooked yet
    let model = folder.write("channel.glb", triangles_model(&channel()));
    folder.cook_model(&model, "game://models/channel");

    let cook = || cook_water_flow_file(&water, &cooked, Some(KEY), false).unwrap();
    let first = cook();
    assert!(first.fresh.is_some());
    let surface = folder.load::<Mesh>("game://water/channel/surface");
    assert_ne!(
        surface.vertices,
        [] as [plana_asset::format::StaticVertex; 0]
    );
    assert_eq!(surface.extra_vertices.len(), surface.vertices.len());
    assert!(
        surface
            .vertices
            .iter()
            .all(|vertex| vertex.normal.direction().y > 0.0)
    );
    // No corner runs up the channel faster than an eddy.
    assert!(
        surface
            .extra_vertices
            .iter()
            .all(|vertex| vertex.uv1[1] < 0.5)
    );

    let bytes = fs::read(folder.path(&first.cooked_path)).unwrap();
    let map = WaterFlowMap::read(&bytes).unwrap();
    assert!(sample(&map, -2.0, -8.0).unwrap().velocity_xz_mps.y < -0.3);
    assert!(WaterFlowMap::read(&bytes[..bytes.len() - 64]).is_err());
    assert!(WaterFlowMap::read(&[]).is_err());

    let again = cook();
    assert!(again.fresh.is_none());
    assert_eq!(again.cooked_path, first.cooked_path);

    let manifest = folder.manifest();
    let surface_entry = &manifest["assets"][&first.surface_mesh_key];
    let surface_file = surface_entry["cooked_path"].as_str().unwrap();
    fs::remove_file(folder.path(surface_file)).unwrap();
    assert!(cook().fresh.is_some());

    let mut of_an_older_engine = bytes;
    let version = offset_of!(ContainerHeader, schema_version);
    of_an_older_engine[version..][..4].copy_from_slice(&(SCHEMA_VERSION - 1).to_le_bytes());
    fs::write(folder.path(&first.cooked_path), of_an_older_engine).unwrap();
    assert!(cook().fresh.is_some());
}

#[test]
fn a_water_file_with_a_mistake_is_refused() {
    const SOURCE: &str = r#"{"position_xz_m": [0, 0], "radius_m": 1, "flow_cubic_m_per_sec": 1}"#;
    let parse = |fields: &str| {
        parse_description(format!(r#"{{"terrain": "game://a", {fields}}}"#).as_bytes())
    };
    parse(&format!(r#""cell_size_m": 0.1, "sources": [{SOURCE}]"#)).unwrap();
    assert!(parse_description(b"{").is_err());
    assert!(parse(r#""cell_size_m": 0.1"#).is_err());
    assert!(parse(&format!(r#""cell_size_m": 0, "sources": [{SOURCE}]"#)).is_err());
    let misspelled = format!(r#""cell_size_m": 0.1, "speed": 1, "sources": [{SOURCE}]"#);
    assert!(parse(&misspelled).is_err());
    let drain = SOURCE.replace(r#"_per_sec": 1"#, r#"_per_sec": -1"#);
    assert!(parse(&format!(r#""cell_size_m": 0.1, "sources": [{drain}]"#)).is_err());
}

#[test]
fn a_river_that_flows_the_other_way_has_the_same_foam() {
    let description = WaterFlowDescription {
        cell_size_m: 0.25,
        sources: vec![WaterSource {
            position_xz_m: Vec2::new(2.0, 1.5),
            radius_m: 0.8,
            flow_cubic_m_per_sec: 0.6,
        }],
        ..WaterFlowDescription::default()
    };
    let map = bake_water_flow(&description, &channel()).unwrap().map;
    let mut turned = map.clone();
    turned.cells.reverse();
    for cell in &mut turned.cells {
        cell.velocity_x_mps = -cell.velocity_x_mps;
        cell.velocity_z_mps = -cell.velocity_z_mps;
        cell.foam = 0.0;
    }
    spread_foam(&mut turned);
    for (cell, turned) in map.cells.iter().zip(turned.cells.iter().rev()) {
        assert_near(turned.foam, cell.foam, 0.02);
    }
}
