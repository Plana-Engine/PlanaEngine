use rapier_trial::humanoid::LIMBS;
use rapier_trial::ragdoll::{RagdollHooks, RagdollSettings, WorldSettings, add_ragdoll, new_world};
use rapier_trial::rapier::prelude::*;
use rapier_trial::starts::{TICKS_PER_SEC, falls};
use rapier_trial::water::{Hull, float};

const SEC: Real = 1.0 / TICKS_PER_SEC as Real;

#[test]
fn the_part_under_water_is_measured_right() {
    let cube = Hull::new(Cuboid::new(Vector::splat(0.5)).to_trimesh());
    let under = cube.below(&Pose::IDENTITY, -0.2);
    assert!((cube.volume - 1.0).abs() < 1e-5);
    assert!((under.volume - 0.3).abs() < 1e-5, "{under:?}");
    assert!((under.center - Vector::new(0.0, -0.35, 0.0)).length() < 1e-5, "{under:?}");

    let tilted = Pose::from_parts(Vector::ZERO, Rotation::from_axis_angle(Vector::new(0.3, 0.5, 0.8).normalize(), 0.7));
    let half = cube.below(&tilted, 0.0);
    assert!((half.volume - 0.5).abs() < 1e-5, "{half:?}");

    let ball = Hull::new(Ball::new(1.0).to_trimesh(48, 48));
    let cap = ball.below(&Pose::IDENTITY, -0.5);
    let share = cap.volume / ball.volume;
    assert!((share - 0.156_25).abs() < 2e-3, "a cap of {share}");
}

#[test]
fn a_crate_floats_as_deep_as_its_density_and_comes_to_rest() {
    for density in [200.0, 500.0, 900.0] {
        let mut world = new_world(WorldSettings::default());
        let half = Vector::new(0.5, 0.3, 0.4);
        let hull = Hull::new(Cuboid::new(half).to_trimesh());
        let body = RigidBodyBuilder::dynamic()
            .translation(Vector::Y * 1.0)
            .rotation(Vector::new(0.2, 0.0, 0.1))
            .can_sleep(false);
        let (body, _) = world.insert(body, ColliderBuilder::cuboid(half.x, half.y, half.z).density(density));
        let mut deepest: Real = 0.0;
        for tick in 0..30 * TICKS_PER_SEC {
            float(&mut world.bodies[body], &hull, 0.0, None, world.gravity.y, SEC);
            world.step();
            if tick > 25 * TICKS_PER_SEC {
                deepest = deepest.max(world.bodies[body].linvel().length());
            }
        }
        let share = hull.below(world.bodies[body].position(), 0.0).volume / hull.volume;
        assert!((share - density / 1000.0).abs() < 0.01, "{density} kg/m3 floats {share} deep");
        assert!(deepest < 0.02, "{density} kg/m3 still bobs at {deepest} m/s");
    }
}

#[test]
fn a_ragdoll_floats_and_a_stone_sinks() {
    let mut world = new_world(WorldSettings { internal_iterations: 2, ..WorldSettings::default() });
    let fall = &falls(1)[0];
    let ragdoll = add_ragdoll(&mut world, 0, fall, Vector::ZERO, RagdollSettings::recommended());
    let hulls: Vec<Hull> = LIMBS
        .iter()
        .map(|limb| {
            let (from, to, radius) = limb.capsule();
            Hull::new(Capsule::new(from, to, radius).to_trimesh(12, 6))
        })
        .collect();
    let stone = RigidBodyBuilder::dynamic().translation(Vector::new(5.0, 0.0, 0.0));
    let (stone, _) = world.insert(stone, ColliderBuilder::ball(0.3).density(2600.0));
    let stone_hull = Hull::new(Ball::new(0.3).to_trimesh(12, 12));
    for _ in 0..15 * TICKS_PER_SEC {
        ragdoll.follow_swing(&mut world);
        for (limb, hull) in ragdoll.limbs.iter().zip(&hulls) {
            float(&mut world.bodies[*limb], hull, 0.0, Some(850.0), world.gravity.y, SEC);
        }
        float(&mut world.bodies[stone], &stone_hull, 0.0, None, world.gravity.y, SEC);
        world.step_with_events(&RagdollHooks, &());
    }
    let chest = &world.bodies[ragdoll.limbs[1]];
    assert!(chest.translation().y.abs() < 0.5, "the chest is at {}", chest.translation());
    let fastest = ragdoll.limbs.iter().map(|limb| world.bodies[*limb].linvel().length()).fold(0.0, Real::max);
    assert!(fastest < 0.3, "still drifts at {fastest} m/s");
    assert!(world.bodies[stone].translation().y < -10.0);
}
