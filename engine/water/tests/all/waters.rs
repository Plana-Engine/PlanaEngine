use plana_core::math::{Vec2, Vec3};
use plana_physics::components::Collider;
use plana_water::components::{Sea, SeaRuntime, StillWater};
use plana_world::components::Transform;
use plana_world::time::{FixedTime, TimePause};

use crate::{Game, assert_near, place};

#[test]
fn still_water_is_found_inside_its_rectangle_down_to_its_bottom() {
    let mut game = Game::new();
    let pool = game.spawn_pool([100.0, 5.0, -50.0], 2.0);
    game.tick(1);

    let water = game.find_water([103.0, 4.0, -51.0]).unwrap();
    assert_eq!(water.water, pool);
    assert_eq!(water.surface, place([103.0, 5.0, -51.0]));
    assert_eq!(water.depth_m, 2.0);
    assert_eq!(water.velocity_mps, Vec3::ZERO);

    assert!(game.find_water([103.0, 20.0, -51.0]).is_some());
    assert!(game.find_water([105.0, 4.0, -51.0]).is_none());
    assert!(game.find_water([103.0, 4.0, -53.0]).is_none());
    assert!(game.find_water([103.0, 0.0, -51.0]).is_none());
}

#[test]
fn of_two_waters_over_each_other_the_one_with_the_nearest_surface_is_found() {
    let mut game = Game::new();
    let low = game.spawn_pool([0.0, 0.0, 0.0], 2.0);
    let high = game.spawn_pool([0.0, 10.0, 0.0], 2.0);
    game.tick(1);
    assert_eq!(game.find_water([0.0, 1.0, 0.0]).unwrap().water, low);
    assert_eq!(game.find_water([0.0, 9.0, 0.0]).unwrap().water, high);
}

#[test]
fn a_body_floats_as_deep_as_its_weight_and_a_heavy_one_sinks() {
    let mut game = Game::new();
    game.spawn_pool([0.0; 3], 30.0);
    let half = game.spawn_box([-2.0, 1.0, 0.0], 500.0);
    let heavy = game.spawn_box([2.0, 1.0, 0.0], 2000.0);
    game.tick(600);
    assert_near(game.position(half).y, 0.0, 0.05);
    assert!(game.position(heavy).y < -5.0);

    game.tick(1200);
    assert!(!game.physics().is_body_active(half));
}

#[test]
fn a_ragdoll_floats_but_a_standing_character_does_not() {
    let mut game = Game::new();
    game.spawn_floor();
    let water = StillWater {
        half_extents_xz_m: Vec2::splat(100.0),
        depth_m: 5.0,
    };
    game.spawn("Pool", [0.0, 5.0, 0.0], water);
    let fallen = game.spawn_character([0.0; 3]);
    let standing = game.spawn_character([5.0, 0.0, 0.0]);
    game.tick(8);
    let standing_y = game.position(standing).y;
    game.let_fall(fallen);
    game.tick(900);
    let limbs = game.physics().ragdoll_limb_poses(fallen);
    assert_near(limbs[0].position.y, 4.85, 0.25);
    assert_near(game.position(standing).y, standing_y, 0.02);
}

#[test]
fn a_box_rides_the_waves_of_a_sea_and_never_falls_asleep_on_them() {
    let mut game = Game::new();
    let wind_speed_mps = 12.0;
    let sea = Sea {
        wind_speed_mps,
        ..Sea::default()
    };
    game.spawn("Sea", [0.0; 3], sea);
    let float = game.spawn_box([0.0, 0.5, 0.0], 500.0);
    game.tick(300);

    let (mut lowest_m, mut highest_m) = (f64::MAX, f64::MIN);
    for _ in 0..30 {
        game.tick(60);
        let position = game.position(float);
        assert_near(position.y, game.water_at(position).surface.y, 0.4);
        assert!(game.physics().is_body_active(float));
        lowest_m = lowest_m.min(position.y);
        highest_m = highest_m.max(position.y);
    }
    assert!(highest_m - lowest_m > 0.4);
}

#[test]
fn the_tide_is_the_height_of_the_sea_entity() {
    let mut game = Game::new();
    let sea = game.spawn("Sea", [0.0; 3], Sea::default());
    game.tick(1);
    let surface_y = |game: &Game| game.find_water([5.0, 0.0, 5.0]).unwrap().surface.y;
    let low_y = surface_y(&game);
    game.world.insert(sea, Transform::at(0.0, 2.0, 0.0));
    game.tick(1);
    assert_near(surface_y(&game) - low_y, 2.0, 0.05);
    assert!(game.find_water([3000.0, 0.0, 0.0]).is_none());
}

#[test]
fn a_box_on_the_sea_and_the_foam_around_it_are_the_same_after_a_rewind() {
    let mut game = Game::new();
    let sea = Sea {
        wind_speed_mps: 14.0,
        ..Sea::default()
    };
    let sea = game.spawn("Sea", [0.0; 3], sea);
    let float = game.spawn_body([0.0, 1.0, 0.0], Collider::default(), 500.0);
    let state = |game: &Game| {
        let moving = game.world.expect::<SeaRuntime>(sea);
        let points = &moving.surface.as_ref().unwrap().patches[0].points;
        let foam: Vec<_> = points.iter().map(|point| point.foam).collect();
        (game.world.expect::<Transform>(float).clone(), foam)
    };
    game.tick(300);
    let saved = game.world.capture_snapshot().unwrap();
    game.tick(200);
    let first = state(&game);
    assert!(first.1.iter().any(|foam| *foam > 0.0));
    game.world.restore_snapshot(&saved).unwrap();
    assert_ne!(state(&game), first);
    game.tick(200);
    let is_same = state(&game) == first;
    assert!(is_same);
}

#[test]
fn crate_at_rest_follows_a_pool_that_is_drained() {
    let mut game = Game::new();
    let pool = game.spawn_pool([0.0; 3], 20.0);
    let raft = game.spawn_box([0.0, 0.2, 0.0], 500.0);
    game.tick(1200);
    assert_near(game.position(raft).y, 0.0, 0.05);
    assert!(!game.physics().is_body_active(raft));
    for tick in 1..=200 {
        game.world
            .insert(pool, Transform::at(0.0, -0.02 * f64::from(tick), 0.0));
        game.tick(1);
    }
    game.tick(300);
    assert_near(game.position(raft).y, -4.0, 0.2);
}

#[test]
fn crate_at_rest_comes_up_when_a_room_is_flooded() {
    let mut game = Game::new();
    game.spawn_floor();
    let pool = game.spawn_pool([0.0, -5.0, 0.0], 5.0);
    let raft = game.spawn_box([0.0, 0.5, 0.0], 300.0);
    game.tick(300);
    assert!(!game.physics().is_body_active(raft));
    for tick in 1..=300 {
        let level_m = -5.0 + 0.04 * f64::from(tick);
        game.world.insert(pool, Transform::at(0.0, level_m, 0.0));
        let depth_m = 5.0 + 0.04 * tick as f32;
        game.world.get_mut::<StillWater>(pool).unwrap().depth_m = depth_m;
        game.tick(1);
    }
    game.tick(600);
    assert_near(game.position(raft).y, 7.2, 0.3);
}

/// The runtime counts ticks on in a pause, with no time in them (`runtime/tick.rs`).
#[test]
fn the_sea_stands_still_while_the_game_is_paused() {
    let mut game = Game::new();
    game.spawn("Sea", [0.0; 3], Sea::default());
    game.tick(60);
    let mut time = game.world.resource::<FixedTime>().unwrap().clone();
    time.delta_sec = 0.0;
    time.pause = TimePause::ByGame;
    game.world.set_resource(time);
    game.tick(1);
    let before_m = game.find_water([5.0, 0.0, 5.0]).unwrap().surface.y;
    let mut most_m = 0.0_f64;
    for _ in 0..120 {
        game.tick(1);
        let now_m = game.find_water([5.0, 0.0, 5.0]).unwrap().surface.y;
        most_m = most_m.max((now_m - before_m).abs());
    }
    assert!(most_m < 1e-6, "the sea moved by {most_m} m in the pause");
}
