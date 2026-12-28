use plana_asset::format::TerrainHeader;
use plana_asset::terrain::Terrain;
use plana_core::math::{Vec2, Vec3};

/// 64 m by 128 m of round hills up to 12 m high; the first ground material changes to the second from West to East.
fn hills() -> Terrain {
    let header = TerrainHeader {
        sample_count_x: 65,
        sample_count_z: 129,
        cell_size_m: 1.0,
        lowest_m: -2.0,
        highest_m: 12.0,
    };
    let mut hills = Terrain {
        header,
        ..Terrain::default()
    };
    for z in 0..header.sample_count_z {
        for x in 0..header.sample_count_x {
            let share = 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
            hills.heights.push((share * 65535.0).round() as u16);
            let second = x * 255 / 64;
            hills.layer_weights_rgba8.push((255 - second) | second << 8);
        }
    }
    hills
}

#[track_caller]
fn assert_near(value: f32, expected: f32) {
    assert!(
        (value - expected).abs() <= 1e-4,
        "{value} is not {expected}"
    );
}

#[test]
fn a_terrain_only_splits_into_whole_tiles() {
    let header = hills().header;
    header.check().unwrap();
    assert_eq!(header.tile_counts(), [1, 2]);
    let uneven = TerrainHeader {
        sample_count_x: 64,
        ..header
    };
    assert!(uneven.check().is_err());
    let flat = TerrainHeader {
        highest_m: header.lowest_m,
        ..header
    };
    assert!(flat.check().is_err());
}

#[test]
fn a_sample_lies_on_the_corners_and_between_them() {
    let hills = hills();
    let corner = hills.corner_m(10, 20);
    assert_near(corner.x, -22.0);
    assert_near(corner.z, -44.0);
    let at = |x: f32, z: f32| hills.sample(Vec2::new(x, z));
    assert_near(at(corner.x, corner.z).unwrap().height_m, corner.y);

    let opposite: Vec3 = hills.corner_m(11, 21);
    let between = at(corner.x + 0.5, corner.z + 0.5).unwrap();
    assert_near(between.height_m, f32::midpoint(corner.y, opposite.y));
    assert_near(between.normal.length(), 1.0);
    assert_near(between.layer_weights.iter().sum(), 1.0);

    assert!(at(32.0, 64.0).is_some());
    assert!(at(32.1, 0.0).is_none());
}
