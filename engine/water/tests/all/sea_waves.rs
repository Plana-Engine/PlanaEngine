use plana_core::math::{DVec2, Vec3};
use plana_water::components::Sea;
use plana_water::sea_waves::{PATCH_COUNT, SeaPoint, SeaSurface, SeaWavePatch, SeaWaves};

use crate::assert_near;

const ALL_WAVES: Vec3 = Vec3::splat(1.0);

fn surface_at(sea: &Sea, time_sec: f64) -> SeaSurface {
    SeaWaves::new(sea).surface_at(time_sec, None)
}

/// Of the highest third of the waves.
fn wave_height_m(surface: &SeaSurface) -> f64 {
    let variance_of = |patch: &SeaWavePatch| {
        let squares = patch
            .points
            .iter()
            .map(|point| f64::from(point.offset_m.y).powi(2));
        squares.sum::<f64>() / patch.points.len() as f64
    };
    4.0 * surface.patches.iter().map(variance_of).sum::<f64>().sqrt()
}

#[test]
fn wind_over_a_long_way_raises_waves_as_high_as_measured_at_sea() {
    let height_m = |wind_speed_mps: f32| {
        let sea = Sea {
            depth_m: 200.0,
            wind_speed_mps,
            fetch_m: 20_000.0,
            ..Sea::default()
        };
        wave_height_m(&surface_at(&sea, 0.0))
    };
    // JONSWAP measured 0.0016 * sqrt(g * fetch) * wind / g for the height of the waves.
    let expected_m = 0.0016 * (9.81_f64 * 20_000.0).sqrt() * 6.0 / 9.81;
    assert_near(height_m(6.0), expected_m, 0.25 * expected_m);
    assert!(height_m(12.0) > 1.5 * expected_m);
}

#[test]
fn the_sea_is_the_same_whenever_the_same_moment_is_asked_for() {
    let sea = Sea::default();
    let find =
        |time_sec: f64| surface_at(&sea, time_sec).find_at(DVec2::new(17.0, -203.0), ALL_WAVES);
    assert_eq!(find(1234.5), find(1234.5));
    assert_ne!(find(1234.5).offset_m, find(3.0).offset_m);
}

#[test]
fn slope_and_velocity_of_the_sea_belong_to_the_surface_that_moves() {
    const TIME_SEC: f64 = 20.0;
    let waves = SeaWaves::new(&Sea::default());
    // Long waves only: the short ones are too steep for a difference over whole cells.
    let long = |time_sec: f64| waves.simulate(0, time_sec);
    let (before, now, after) = (long(TIME_SEC - 0.01), long(TIME_SEC), long(TIME_SEC + 0.01));
    for cell in [0, 5000, 12_345] {
        let moved_m = after.points[cell].offset_m - before.points[cell].offset_m;
        let off_mps = (now.points[cell].velocity_mps - moved_m / 0.02).length();
        assert!(off_mps < 0.01, "{off_mps}");
    }

    let mut surface = waves.surface_at(TIME_SEC, None);
    for patch in &mut surface.patches[1..PATCH_COUNT] {
        patch.points.fill(SeaPoint::default());
    }
    const REACH_M: f64 = 0.7;
    let find = |x: f64| surface.find_at(DVec2::new(x, 40.0), ALL_WAVES);
    for place in 0..12 {
        let x = 9.0 * f64::from(place);
        let climb = f64::from(find(x + REACH_M).offset_m.y - find(x - REACH_M).offset_m.y);
        assert_near(find(x).slope.x.into(), climb / (2.0 * REACH_M), 0.06);
    }
}

#[test]
fn folded_crests_leave_foam_that_fades() {
    let patch = |folds: [f32; 2]| SeaWavePatch {
        size_m: 1.0,
        points: folds
            .map(|fold| SeaPoint {
                fold,
                ..SeaPoint::default()
            })
            .to_vec(),
    };
    let mut crest = patch([0.4, 1.0]);
    crest.add_foam(None);
    assert_eq!([crest.points[0].foam, crest.points[1].foam], [1.0, 0.0]);

    let mut later = patch([1.0, 1.0]);
    later.add_foam(Some((&crest, 1.0)));
    assert!((0.3..0.9).contains(&later.points[0].foam));
    assert_eq!(later.points[1].foam, 0.0);
}
