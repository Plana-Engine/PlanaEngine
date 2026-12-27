use plana_cooker::terrain_grid::WaterTerrain;
use plana_cooker::water_simulation::{
    WaterAverageCell, WaterFlowSimulation, WaterSource, settle_water_flow,
};
use plana_core::math::Vec2;
use rayon::ThreadPoolBuilder;

use crate::assert_near;

fn terrain(
    [count_x, count_z]: [u32; 2],
    cell_size_m: f32,
    height_at: impl Fn(u32, u32) -> f32,
) -> WaterTerrain {
    WaterTerrain {
        cell_count_x: count_x,
        cell_count_z: count_z,
        cell_size_m,
        min_xz_m: Vec2::ZERO,
        ground_heights_m: (0..count_x * count_z)
            .map(|cell| Some(height_at(cell % count_x, cell / count_x)))
            .collect(),
    }
}

/// One source per cell across a channel with walls on both sides, so that the flow is the same over its width.
fn feed_across(terrain: &WaterTerrain, row: u32, flow_square_m_per_sec: f32) -> Vec<WaterSource> {
    (1..terrain.cell_count_x - 1)
        .map(|x| WaterSource {
            position_xz_m: Vec2::new(x as f32 + 0.5, row as f32 + 0.5) * terrain.cell_size_m,
            radius_m: 0.4 * terrain.cell_size_m,
            flow_cubic_m_per_sec: flow_square_m_per_sec * terrain.cell_size_m,
        })
        .collect()
}

fn rough_ground(x: u32, z: u32) -> f32 {
    0.1 * ((x * 7 + z * 13) % 9) as f32
}

fn largest_discharge(cells: &[WaterAverageCell]) -> f32 {
    let discharges = cells
        .iter()
        .map(|cell| cell.discharge_xz_square_m_per_sec.length());
    discharges.fold(0.0, f32::max)
}

#[test]
fn water_at_rest_around_an_island_stays_at_rest() {
    let lake = terrain([40, 30], 0.25, |x, z| {
        if x == 0 || z == 0 || x == 39 || z == 29 {
            5.0
        } else if (x as f32 - 20.0).hypot(z as f32 - 15.0) < 4.0 {
            3.0
        } else {
            rough_ground(x, z)
        }
    });
    let mut simulation = WaterFlowSimulation::new(&lake, &[], 0.03).unwrap();
    simulation.fill_to(1.5);
    let before = simulation.measure_volume_cubic_m();
    assert!(largest_discharge(&simulation.advance(10.0)) < 1e-4);
    let change = simulation.measure_volume_cubic_m() / before - 1.0;
    assert!(change.abs() < 1e-6);
}

#[test]
fn a_finer_grid_takes_over_the_water_of_a_coarser_one() {
    let basin = |x, z| {
        if x == 0 || z == 0 || x == 15 || z == 11 {
            5.0
        } else {
            rough_ground(x, z)
        }
    };
    let coarse_terrain = terrain([16, 12], 0.5, basin);
    let fine_terrain = terrain([32, 24], 0.25, |x, z| basin(x / 2, z / 2));
    let mut coarse = WaterFlowSimulation::new(&coarse_terrain, &[], 0.03).unwrap();
    let mut fine = WaterFlowSimulation::new(&fine_terrain, &[], 0.03).unwrap();
    coarse.fill_to(1.5);
    let lake = coarse.advance(1.0);
    fine.start_from(&coarse_terrain, &lake);
    let change = fine.measure_volume_cubic_m() / coarse.measure_volume_cubic_m() - 1.0;
    assert!(change.abs() < 1e-4);
    assert!(largest_discharge(&fine.advance(5.0)) < 1e-3);
}

#[test]
fn water_on_an_even_slope_settles_at_the_depth_of_mannings_formula() {
    const ROUGHNESS: f32 = 0.03;
    const FLOW: f32 = 0.5; // m2/s
    for slope in [0.05_f32, 0.7] {
        let channel = terrain([8, 100], 0.25, |x, z| {
            if x == 0 || x == 7 || z == 0 {
                200.0
            } else {
                (100 - z) as f32 * 0.25 * slope
            }
        });
        let sources = feed_across(&channel, 1, FLOW);
        let mut simulation = WaterFlowSimulation::new(&channel, &sources, ROUGHNESS).unwrap();
        let inflow = f64::from(FLOW * 0.25 * 6.0);
        let settled = settle_water_flow(&mut simulation, inflow, 2000.0).unwrap();
        let middle = &settled.cells[60 * 8 + 4];
        let expected_m = (ROUGHNESS * FLOW / slope.sqrt()).powf(0.6);
        assert_near(middle.depth_m, expected_m, 0.01 * expected_m);
        assert_near(middle.discharge_xz_square_m_per_sec.y, FLOW, 0.02 * FLOW);
        assert_near(middle.discharge_xz_square_m_per_sec.x, 0.0, 1e-3);
    }
}

#[test]
fn water_backs_up_in_front_of_a_sill_as_high_as_the_energy_balance_says() {
    const CELL_SIZE_M: f32 = 0.2;
    const FLOW: f32 = 1.53; // m2/s
    let channel = terrain([5, 125], CELL_SIZE_M, |x, z| {
        let from_crest_m = (z as f32 + 0.5) * CELL_SIZE_M - 10.0;
        if x == 0 || x == 4 || z == 0 {
            20.0
        } else {
            (0.2 - 0.05 * from_crest_m * from_crest_m).max(0.0)
        }
    });
    let sources = feed_across(&channel, 5, FLOW);
    let mut simulation = WaterFlowSimulation::new(&channel, &sources, 0.0).unwrap();
    let inflow = f64::from(FLOW * CELL_SIZE_M * 3.0);
    let settled = settle_water_flow(&mut simulation, inflow, 4000.0).unwrap();
    // Critical flow over a 0.2 m crest without friction (SWASHES, transcritical flow without shock).
    assert_near(settled.cells[25 * 5 + 2].depth_m, 1.0144, 0.005);
}

#[test]
fn the_same_river_gives_the_same_bytes_on_any_number_of_threads() {
    let brook = terrain([20, 60], 0.25, |x, z| {
        if x == 0 || x == 19 || z == 0 {
            return 5.0;
        }
        let from_rock = (x as f32 - 9.0).hypot(z as f32 - 25.0);
        let rock = (1.2 - 0.4 * from_rock).max(0.0);
        let rough = 0.02 * ((x * 7 + z * 13) % 5) as f32;
        0.01 * (60 - z) as f32 + rock + rough
    });
    let run = |threads| {
        let pool = ThreadPoolBuilder::new()
            .num_threads(threads)
            .build()
            .unwrap();
        pool.install(|| {
            let sources = feed_across(&brook, 2, 0.3);
            let mut simulation = WaterFlowSimulation::new(&brook, &sources, 0.04).unwrap();
            simulation.advance(20.0)
        })
    };
    let bits = |cells: &[WaterAverageCell]| -> Vec<[u32; 3]> {
        let bits_of = |cell: &WaterAverageCell| {
            let discharge = cell.discharge_xz_square_m_per_sec;
            [cell.depth_m, discharge.x, discharge.y].map(f32::to_bits)
        };
        cells.iter().map(bits_of).collect()
    };
    let alone = run(1);
    assert!(alone[40 * 20 + 9].discharge_xz_square_m_per_sec.y > 0.0);
    assert_eq!(bits(&alone), bits(&run(3)));
    assert_eq!(bits(&alone), bits(&run(3)));
}

#[test]
fn water_that_cannot_leave_or_has_no_ground_under_it_is_refused() {
    let basin = terrain([12, 12], 0.5, |x, z| {
        if x == 0 || z == 0 || x == 11 || z == 11 {
            1000.0
        } else {
            0.0
        }
    });
    let source_at = |x| WaterSource {
        position_xz_m: Vec2::new(x, 3.0),
        radius_m: 1.0,
        flow_cubic_m_per_sec: 0.5,
    };
    let mut simulation = WaterFlowSimulation::new(&basin, &[source_at(3.0)], 0.03).unwrap();
    assert!(settle_water_flow(&mut simulation, 0.5, 60.0).is_err());
    assert!(WaterFlowSimulation::new(&basin, &[source_at(30.0)], 0.03).is_err());
}
