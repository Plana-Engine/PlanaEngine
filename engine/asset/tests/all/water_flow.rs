use std::f32::consts::SQRT_2;

use plana_asset::format::{WaterFlowCell, WaterFlowHeader};
use plana_asset::water_flow::WaterFlowMap;
use plana_core::math::Vec3;

#[test]
fn the_banks_of_a_river_are_wet_a_little_above_the_water_and_less_the_farther_they_are() {
    let dry = WaterFlowCell {
        surface_height_m: 9.0,
        ..WaterFlowCell::default()
    };
    let mut map = WaterFlowMap {
        header: WaterFlowHeader {
            cell_count_x: 5,
            cell_count_z: 3,
            cell_size_m: 2.0,
            min_x_m: -4.0,
            ..WaterFlowHeader::default()
        },
        cells: vec![dry; 15],
    };
    assert!(map.find_banks().is_none());
    for (cell, surface_height_m, depth_m) in [(6, 1.0, 1.0), (8, 3.0, 0.5)] {
        map.cells[cell].surface_height_m = surface_height_m;
        map.cells[cell].depth_m = depth_m;
    }
    let banks = map.find_banks().unwrap();
    assert_eq!(banks.min_m, Vec3::new(-4.0, 0.0, 0.0));
    assert_eq!(banks.max_m.x, 6.0);
    assert!(banks.max_m.y > 3.0);
    for (cell, height_m) in [
        (6, 1.0),
        (8, 3.0),
        (7, 2.5),
        // From the higher water, around the lower.
        (5, 2.5 - SQRT_2),
        (4, 3.0 - 0.5 * SQRT_2),
        (10, 2.0 - 0.5 * SQRT_2),
    ] {
        let found_m = (0.5 + 0.5 * banks.wet_heights[cell]) * banks.max_m.y;
        assert!((found_m - height_m).abs() < 1e-4, "{cell}: {found_m} m");
    }
}
