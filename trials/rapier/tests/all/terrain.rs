use rapier_trial::humanoid::LIMB_COUNT;
use rapier_trial::ragdoll::{RagdollHooks, RagdollSettings, WorldSettings, add_ragdoll, new_world};
use rapier_trial::rapier::prelude::*;
use rapier_trial::starts::{TICKS_PER_SEC, falls};
use rapier_trial::terrain::{hills, terrain};

#[test]
fn a_box_slides_over_flat_cells_without_hopping() {
    let mut world = new_world(WorldSettings::default());
    world.insert_collider(terrain(129, 128.0, |_, _| 0.0).friction(0.0), None);
    let body =
        RigidBodyBuilder::dynamic().translation(Vector::new(-50.0, 0.25, 0.3)).linvel(Vector::new(20.0, 0.0, 3.0));
    let (body, _) = world.insert(body, ColliderBuilder::cuboid(0.25, 0.25, 0.25).friction(0.0));
    for _ in 0..4 * TICKS_PER_SEC {
        world.step();
        let body = &world.bodies[body];
        assert!((body.translation().y - 0.25).abs() < 0.01, "hopped to {}", body.translation());
    }
    assert!((world.bodies[body].linvel().x - 20.0).abs() < 0.1);
}

#[test]
fn nothing_falls_through_hills() {
    let mut world = new_world(WorldSettings::default());
    world.insert_collider(terrain(257, 256.0, hills), None);
    let mut bodies = Vec::new();
    for index in 0..200_u32 {
        let (x, z) = ((index % 20) as Real * 5.0 - 50.0, (index / 20) as Real * 5.0 - 25.0);
        let body = RigidBodyBuilder::dynamic()
            .translation(Vector::new(x, 8.0, z))
            .linvel(Vector::new(0.0, -40.0, 0.0))
            .soft_ccd_prediction(1.0);
        let collider = match index % 3 {
            0 => ColliderBuilder::ball(0.1),
            1 => ColliderBuilder::cuboid(0.15, 0.1, 0.2),
            _ => ColliderBuilder::capsule_y(0.2, 0.06),
        };
        bodies.push(world.insert(body, collider).0);
    }
    for _ in 0..5 * TICKS_PER_SEC {
        world.step();
    }
    for body in bodies {
        let at = world.bodies[body].translation();
        assert!(at.y > hills(at.x, at.z) - 0.1, "fell through at {at}");
    }
}

#[test]
fn ragdolls_lie_on_hills() {
    let falls = falls(8);
    let mut world = new_world(WorldSettings { internal_iterations: 2, ..WorldSettings::default() });
    world.insert_collider(terrain(257, 256.0, hills).friction(0.68), None);
    let ragdolls: Vec<_> = falls
        .iter()
        .enumerate()
        .map(|(id, fall)| {
            let (x, z) = (6.0 * id as Real - 20.0, 3.0);
            let lift = Vector::new(x, hills(x, z) + 0.3 - fall.limbs[0].translation.y + 0.94, z);
            add_ragdoll(&mut world, id as u32, fall, lift, RagdollSettings::recommended())
        })
        .collect();
    for _ in 0..6 * TICKS_PER_SEC {
        ragdolls.iter().for_each(|ragdoll| ragdoll.follow_swing(&mut world));
        world.step_with_events(&RagdollHooks, &());
    }
    for ragdoll in &ragdolls {
        for limb in 0..LIMB_COUNT {
            let at = world.bodies[ragdoll.limbs[limb]].center_of_mass();
            assert!(at.y > hills(at.x, at.z) - 0.02, "limb {limb} is in the ground at {at}");
        }
    }
}

#[test]
fn a_hole_in_the_ground_lets_things_through() {
    let mut field = terrain(65, 64.0, |_, _| 0.0);
    let shape = field.shape.make_mut().as_heightfield_mut().unwrap();
    for (row, column) in [(31, 31), (31, 32), (32, 31), (32, 32)] {
        shape.set_cell_status(row, column, HeightFieldCellStatus::CELL_REMOVED);
    }
    let mut world = new_world(WorldSettings::default());
    world.insert_collider(field, None);
    let drop_at = |world: &mut PhysicsWorld, x: Real| {
        world.insert(RigidBodyBuilder::dynamic().translation(Vector::new(x, 1.0, 0.0)), ColliderBuilder::ball(0.3)).0
    };
    let (in_hole, beside) = (drop_at(&mut world, 0.0), drop_at(&mut world, 3.0));
    for _ in 0..2 * TICKS_PER_SEC {
        world.step();
    }
    assert!(world.bodies[in_hole].translation().y < -5.0);
    assert!((world.bodies[beside].translation().y - 0.3).abs() < 0.02);
}
