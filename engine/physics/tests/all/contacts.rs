//! What is reported when things begin to touch.

use plana_core::math::Vec3;
use plana_physics::components::{Collider, CollisionMessage, LockedAxes, RigidBody};
use plana_world::entity::EntityId;

use crate::colliders::{mesh_collider, stage_with_assets, two_blocks};
use crate::{Stage, ball_of, box_of};

/// What the entity begins to touch in each of the next ticks.
fn touches(stage: &mut Stage, entity: EntityId, ticks: usize) -> Vec<Vec<EntityId>> {
    let tick = |_| {
        stage.step(1);
        let entities = stage.world.entities();
        let contacts = stage.world.messages::<CollisionMessage>().iter();
        contacts
            .flat_map(|contact| contact.sides(entities))
            .filter(|side| side.mine == Some(entity))
            .filter_map(|side| side.other)
            .collect()
    };
    (0..ticks).map(tick).collect()
}

fn first_touches(stage: &mut Stage, entity: EntityId) -> Vec<EntityId> {
    let mut ticks = touches(stage, entity, 60).into_iter();
    ticks
        .find(|touched| !touched.is_empty())
        .unwrap_or_default()
}

fn without_friction(collider: Collider) -> Collider {
    Collider {
        override_friction: 0.0,
        ..collider
    }
}

fn sliding() -> RigidBody {
    RigidBody {
        initial_linear_velocity_mps: Vec3::X * 0.5,
        ..RigidBody::default()
    }
}

#[test]
fn a_ball_that_flies_into_a_corner_reports_the_floor_and_both_walls() {
    let mut stage = Stage::new();
    let floor = stage.floor();
    let left = stage.spawn([-0.5, 0.0, 0.0], box_of([0.5, 20.0, 20.0]));
    let back = stage.spawn([0.0, 0.0, -0.5], box_of([20.0, 20.0, 0.5]));
    let flying = RigidBody {
        gravity_scale: 0.0,
        initial_linear_velocity_mps: Vec3::splat(-4.0),
        ..RigidBody::default()
    };
    let ball = stage.spawn_body([1.0; 3], ball_of(0.25), flying);
    assert_eq!(first_touches(&mut stage, ball), [floor, left, back]);
}

#[test]
fn a_plate_that_falls_on_two_tables_reports_each_once() {
    let (mut stage, assets) = stage_with_assets();
    let path = "engine://test/two_blocks";
    let _mesh = assets.add_made(path, two_blocks(2.0));
    let tables = [-1.0, 1.0].map(|z| stage.spawn([0.0, 0.0, z], mesh_collider(path)));
    let plate = box_of([2.0, 0.1, 2.0]);
    let plate = stage.spawn_body([0.0, 1.0, 0.0], plate, RigidBody::default());
    assert_eq!(first_touches(&mut stage, plate), tables);
}

#[test]
fn a_ball_that_goes_from_part_to_part_of_a_still_thing_reports_it_once() {
    let (mut stage, assets) = stage_with_assets();
    let path = "engine://test/long_block";
    let _mesh = assets.add_made(path, two_blocks(1.0));
    let block = stage.spawn([0.0; 3], mesh_collider(path));
    let ball = without_friction(ball_of(0.25));
    let ball = stage.spawn_body([-0.3, 0.75, 0.0], ball, sliding());
    let _ = block;
    let places: Vec<String> = (0..90)
        .map(|_| {
            let touched = touches(&mut stage, ball, 1).concat().len();
            let at = stage.position(ball);
            format!("{:.4} {:.4} {touched}", at.x, at.y)
        })
        .collect();
    panic!("PLACES {places:?}");
}

#[test]
fn a_thing_of_two_parts_that_slides_over_a_still_one_reports_it_once() {
    let (mut stage, assets) = stage_with_assets();
    let path = "engine://test/long_block";
    let _mesh = assets.add_made(path, two_blocks(1.0));
    let post = stage.spawn([0.0; 3], ball_of(0.5));
    let sled = without_friction(mesh_collider(path));
    let sled = stage.spawn_body([-0.3, 1.0, 0.0], sled, sliding());
    let level = LockedAxes {
        lock_rotation_x: true,
        lock_rotation_y: true,
        lock_rotation_z: true,
        ..LockedAxes::default()
    };
    stage.world.insert(sled, level);
    assert_eq!(touches(&mut stage, sled, 90).concat(), [post]);
    assert!(stage.position(sled).x > 0.2);
}
