use rapier_trial::character::{Character, STEP_UP_M};
use rapier_trial::ragdoll::{WorldSettings, new_world};
use rapier_trial::rapier::prelude::*;
use rapier_trial::starts::TICKS_PER_SEC;
use rapier_trial::terrain::{hills, terrain};

const WALK: Vector = Vector::new(0.0, 0.0, -1.6);
const RUN: Vector = Vector::new(0.0, 0.0, -4.0);

fn world_with(boxes: &[([Real; 3], [Real; 3])]) -> PhysicsWorld {
    let mut world = new_world(WorldSettings::default());
    world.insert_collider(ColliderBuilder::cuboid(50.0, 0.5, 50.0).translation(Vector::new(0.0, -0.5, 0.0)), None);
    for (half, center) in boxes {
        let collider = ColliderBuilder::cuboid(half[0], half[1], half[2]);
        world.insert_collider(collider.translation(Vector::from_array(*center)), None);
    }
    world.step();
    world
}

fn walk(world: &mut PhysicsWorld, character: &mut Character, velocity: Vector, seconds: usize) -> Vec<Vector> {
    (0..seconds * TICKS_PER_SEC)
        .map(|_| {
            world.step();
            character.step(world, velocity);
            character.feet()
        })
        .collect()
}

#[test]
fn walks_at_the_speed_asked_for_in_every_direction_and_keeps_its_height() {
    for height in [0.0, 1.3, 137.7, 2049.1] {
        for direction in 0..24 {
            let (x, z) = (direction as Real * 0.2618).sin_cos();
            let velocity = Vector::new(x, 0.0, z) * (1.6 + 0.1 * direction as Real);
            let mut world = new_world(WorldSettings::default());
            let floor = ColliderBuilder::cuboid(50.0, 0.5, 50.0).translation(Vector::new(0.0, height - 0.5, 0.0));
            world.insert_collider(floor, None);
            world.step();
            let start = Vector::new(0.0, height, 0.0);
            let mut character = Character::standing_at(start);
            let feet = walk(&mut world, &mut character, velocity, 2);
            let off = (feet[feet.len() - 1] - start - velocity * 2.0).length();
            assert!(off < 0.01, "{off} m off with {velocity} at {height} m");
            assert!(feet.iter().all(|feet| (feet.y - height).abs() < 0.02));
            assert!(character.grounded);
        }
    }
}

#[test]
fn climbs_and_descends_stairs_without_leaving_them() {
    let steps: Vec<_> = (0..8_u8)
        .map(|step| {
            let top = 0.18 * Real::from(step + 1);
            ([2.0, top * 0.5, 0.15], [0.0, top * 0.5, -2.0 - 0.3 * Real::from(step)])
        })
        .chain([([2.0, 0.72, 2.0], [0.0, 0.72, -6.25])])
        .collect();
    let mut world = world_with(&steps);
    let mut character = Character::standing_at(Vector::ZERO);
    let up = walk(&mut world, &mut character, WALK, 4);
    assert!((up[up.len() - 1].y - 1.44).abs() < 0.05, "climbed to {}", up[up.len() - 1]);
    let mut in_air = 0;
    for _ in 0..4 * TICKS_PER_SEC {
        character.step(&mut world, -WALK);
        in_air += u32::from(!character.grounded);
    }
    assert!(character.feet().y.abs() < 0.05, "descended to {}", character.feet());
    assert!(in_air < 5, "left the stairs for {in_air} ticks");
}

#[test]
fn climbs_a_step_as_high_as_allowed_but_no_higher() {
    for (height, climbs) in [(STEP_UP_M - 0.04, true), (STEP_UP_M + 0.08, false)] {
        let mut world = world_with(&[([2.0, height * 0.5, 2.0], [0.0, height * 0.5, -3.5])]);
        let mut character = Character::standing_at(Vector::ZERO);
        walk(&mut world, &mut character, WALK, 2);
        assert_eq!(character.feet().y > height * 0.9, climbs, "a step of {height} m: {}", character.feet());
    }
}

#[test]
fn climbs_gentle_slopes_and_slides_down_steep_ones() {
    for (degrees, climbs) in [(20.0, true), (40.0, true), (55.0, false)] {
        let angle = Real::to_radians(degrees);
        let mut world = world_with(&[]);
        let slope = ColliderBuilder::cuboid(5.0, 0.5, 10.0)
            .position(Pose::from_parts(Vector::new(0.0, 0.0, -1.0), Rotation::from_axis_angle(Vector::X, angle)))
            .build();
        world.insert_collider(slope, None);
        world.step();
        let mut character = Character::standing_at(Vector::new(0.0, 0.0, 1.0));
        walk(&mut world, &mut character, WALK, 4);
        assert_eq!(character.feet().y > 1.0, climbs, "{degrees} degrees: {}", character.feet());
    }
}

#[test]
fn slides_along_a_wall_and_does_not_stick_in_a_corner() {
    let mut world = world_with(&[([5.0, 2.0, 0.5], [0.0, 2.0, -2.5]), ([0.5, 2.0, 5.0], [3.5, 2.0, 0.0])]);
    let mut character = Character::standing_at(Vector::ZERO);
    let speed = 2.5;
    walk(&mut world, &mut character, Vector::new(speed, 0.0, -speed), 3);
    let corner = character.feet();
    assert!((corner.x - 2.65).abs() < 0.06 && (corner.z + 1.65).abs() < 0.06, "stopped at {corner}");
    walk(&mut world, &mut character, Vector::new(-speed, 0.0, 0.0), 1);
    assert!(character.feet().x < 0.4, "stuck at {}", character.feet());
}

#[test]
fn jumps_and_lands() {
    let mut world = world_with(&[]);
    let mut character = Character::standing_at(Vector::ZERO);
    walk(&mut world, &mut character, Vector::ZERO, 1);
    character.jump(5.4);
    let feet = walk(&mut world, &mut character, Vector::ZERO, 2);
    let highest = feet.iter().fold(0.0, |top: Real, feet| top.max(feet.y));
    assert!((highest - 1.19).abs() < 0.06, "jumped {highest} m");
    assert!(character.grounded && character.feet().y.abs() < 0.03);
}

#[test]
fn does_not_fall_through_a_thin_floor() {
    let mut world = world_with(&[([5.0, 0.02, 5.0], [0.0, 3.0, 0.0])]);
    let mut character = Character::standing_at(Vector::new(0.0, 60.0, 0.0));
    character.grounded = false;
    walk(&mut world, &mut character, Vector::ZERO, 6);
    assert!((character.feet().y - 3.02).abs() < 0.05, "landed at {}", character.feet());
}

#[test]
fn rides_lifts_and_moving_platforms() {
    for height in [1.3, 5.0, 137.7, 2049.1] {
        for (x, y, z) in
            [(0.0, 1.0, 0.0), (1.5, 0.0, 0.0), (0.5, -0.4, 0.5), (3.7, 0.0, -2.9), (0.0, -3.0, 0.0), (0.0, 3.0, 0.0)]
        {
            let velocity = Vector::new(x, y, z);
            let mut world = new_world(WorldSettings::default());
            let top = Vector::new(0.0, height, 0.0);
            let body = RigidBodyBuilder::kinematic_velocity_based().translation(top - Vector::Y * 0.1).linvel(velocity);
            world.insert(body, ColliderBuilder::cuboid(1.5, 0.1, 1.5));
            world.step();
            let mut character = Character::standing_at(top + velocity / TICKS_PER_SEC as Real);
            character.step(&mut world, Vector::ZERO);
            walk(&mut world, &mut character, Vector::ZERO, 3);
            let expected = top + velocity * (3.0 + 1.0 / TICKS_PER_SEC as Real);
            let off = (character.feet() - expected).length();
            assert!(off < 0.03, "{velocity} at {height} m: {} for {expected}", character.feet());
        }
    }
}

#[test]
fn pushes_a_crate_but_not_a_car() {
    for (mass, moves) in [(20.0, true), (20_000.0, false)] {
        let mut world = world_with(&[]);
        let body = RigidBodyBuilder::dynamic().translation(Vector::new(0.0, 0.5, -1.5));
        let (crate_body, _) = world.insert(body, ColliderBuilder::cuboid(0.5, 0.5, 0.5).mass(mass));
        let mut character = Character::standing_at(Vector::ZERO);
        walk(&mut world, &mut character, WALK, 2);
        let moved = -1.5 - world.bodies[crate_body].translation().z;
        assert_eq!(moved > 0.5, moves, "{mass} kg moved {moved} m");
        assert!(world.bodies[crate_body].linvel().length() < 4.0);
    }
}

#[test]
fn runs_over_hills_without_getting_stuck() {
    let mut world = new_world(WorldSettings::default());
    world.insert_collider(terrain(257, 256.0, hills), None);
    world.step();
    let mut character = Character::standing_at(Vector::new(0.0, hills(0.0, 60.0) + 0.05, 60.0));
    let feet = walk(&mut world, &mut character, RUN, 25);
    let slowest = feet.windows(60).map(|w| w[0].z - w[59].z).fold(Real::INFINITY, Real::min);
    assert!(slowest > 2.0, "only {slowest} m in one second");
    for feet in feet {
        let off = feet.y - hills(feet.x, feet.z);
        assert!((-0.1..0.35).contains(&off), "{off} m over the ground at {feet}");
    }
}

#[test]
fn turns_with_a_carousel() {
    let mut world = new_world(WorldSettings::default());
    let body = RigidBodyBuilder::kinematic_velocity_based().angvel(Vector::Y * 1.5);
    let (body, _) = world.insert(body, ColliderBuilder::cylinder(0.1, 4.0));
    world.step();
    let mut character = Character::standing_at(Vector::new(3.0, 0.1, 0.0));
    character.step(&mut world, Vector::ZERO);
    let place = |world: &PhysicsWorld, at: Vector| world.bodies[body].position().inverse_transform_point(at);
    let start = place(&world, character.feet());
    walk(&mut world, &mut character, Vector::ZERO, 10);
    let slipped = (place(&world, character.feet()) - start).length();
    assert!(slipped < 0.03, "slipped {slipped} m");
}
