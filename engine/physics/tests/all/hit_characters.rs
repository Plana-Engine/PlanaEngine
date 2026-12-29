//! Bodies that hit or squeeze a standing character, and what sensors find of one that is held.

use plana_core::math::{Vec2, Vec3};
use plana_physics::character::{CharacterExternalControl, CharacterMoveInput};
use plana_physics::components::{Collider, RigidBody, Sensor, SensorExitedMessage, SensorRuntime};
use plana_world::entity::EntityId;

use crate::{Stage, assert_near, ball_of, box_of};

fn thrown(mass_kg: f32, velocity_mps: Vec3) -> RigidBody {
    RigidBody {
        mass_kg,
        initial_linear_velocity_mps: velocity_mps,
        ..RigidBody::default()
    }
}

fn wide_floor(stage: &mut Stage) {
    stage.spawn([0.0, -0.5, 0.0], box_of([60.0, 0.5, 60.0]));
}

fn inside_count(stage: &Stage, sensor: EntityId) -> usize {
    stage.world.expect::<SensorRuntime>(sensor).inside.len()
}

#[test]
fn ball_knocks_standing_character_through_wall() {
    let mut stage = Stage::new();
    wide_floor(&mut stage);
    stage.spawn([-0.5, 2.0, 0.0], box_of([0.1, 2.0, 20.0]));
    let hero = stage.spawn_character([0.0; 3]);
    stage.step(5);
    assert_near(stage.position(hero).x, 0.0, 0.01);
    let football = thrown(0.45, Vec3::new(-15.0, 0.0, 0.0));
    stage.spawn_body([3.0, 1.0, 0.0], ball_of(0.11), football);
    stage.step(180);
    let x = stage.position(hero).x;
    assert!(x > -0.4, "the character is behind the wall, at {x}");
}

#[test]
fn pushed_crate_squeezes_standing_character_through_wall() {
    let mut stage = Stage::new();
    wide_floor(&mut stage);
    stage.spawn([-0.5, 2.0, 0.0], box_of([0.1, 2.0, 20.0]));
    let standing = stage.spawn_character([0.0; 3]);
    stage.spawn_body([1.0, 0.4, 0.0], box_of([0.4; 3]), RigidBody::default());
    let walker = stage.spawn_character([2.0, 0.0, 0.0]);
    let input = stage.world.get_mut::<CharacterMoveInput>(walker).unwrap();
    input.move_input = Vec2::new(-1.0, 0.0);
    stage.step(300);
    assert!(stage.position(walker).x < 1.9, "the walker did not walk");
    let x = stage.position(standing).x;
    assert!(x > -0.4, "the character is behind the wall, at {x}");
}

#[test]
fn falling_crate_does_not_press_character_into_the_floor() {
    let mut stage = Stage::new();
    wide_floor(&mut stage);
    let hero = stage.spawn_character([0.0; 3]);
    stage.step(5);
    stage.spawn_body([0.0, 5.0, 0.0], Collider::default(), RigidBody::default());
    let mut lowest_m = 0.0_f64;
    for _ in 0..240 {
        stage.step(1);
        lowest_m = lowest_m.min(stage.position(hero).y);
    }
    assert!(lowest_m > -0.05, "the feet were at {lowest_m}");
}

#[test]
fn light_ball_does_not_carry_a_heavy_character_along() {
    let mut stage = Stage::new();
    wide_floor(&mut stage);
    let hero = stage.spawn_character([0.0; 3]);
    stage.step(5);
    let ball = thrown(0.05, Vec3::new(-20.0, 0.0, 0.0));
    let ball = stage.spawn_body([3.0, 1.0, 0.0], ball_of(0.05), ball);
    stage.step(120);
    assert!(stage.position(ball).x < 2.0, "the ball did not fly");
    let moved_m = stage.position(hero).x.abs();
    assert!(moved_m < 0.5, "50 g moved 75 kg by {moved_m} m");
}

#[test]
fn sensor_keeps_a_character_that_something_else_moves() {
    let mut stage = Stage::new();
    stage.floor();
    let zone = stage.spawn([0.0, 1.0, 0.0], box_of([2.0, 1.0, 2.0]));
    stage.world.insert(zone, Sensor::default());
    let hero = stage.spawn_character([0.0; 3]);
    stage.step(5);
    assert_eq!(inside_count(&stage, zone), 1);
    stage.world.insert(hero, CharacterExternalControl {});
    stage.step(1);
    let exited = stage.world.messages::<SensorExitedMessage>().len();
    assert_eq!((exited, inside_count(&stage, zone)), (0, 1));
}
