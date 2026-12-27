//! A ragdoll in Rapier.

use crate::humanoid::{
    ANGULAR_DAMPING_PER_SEC, FRICTION, HINGE_MIN_DEG, JointKind, LIMB_COUNT, LIMBS, LINEAR_DAMPING_PER_SEC, LimbJoint,
    RESTITUTION,
};
use crate::rapier::prelude::*;
use crate::starts::{FALL_TICKS, Fall, StaticBox, TICKS_PER_SEC};

/// With Rapier's own 0.05 every fifth ragdoll never sleeps.
const SLEEP_SPEED: Real = 0.2;

/// Rapier's defaults, but for the length of a tick.
pub fn new_world() -> PhysicsWorld {
    let mut world = PhysicsWorld::new();
    world.integration_parameters.dt = 1.0 / TICKS_PER_SEC as Real;
    world
}

pub fn add_static_boxes(world: &mut PhysicsWorld, fall: &Fall, offset: Vector) {
    for StaticBox { half_extents: half, center } in &fall.boxes {
        let collider = ColliderBuilder::cuboid(half.x, half.y, half.z)
            .translation(*center + offset)
            .friction(FRICTION)
            .restitution(0.0);
        world.insert_collider(collider, None);
    }
}

pub type Limbs = [RigidBodyHandle; LIMB_COUNT];

pub fn add_ragdoll(world: &mut PhysicsWorld, fall: &Fall, offset: Vector) -> Limbs {
    let limbs: Limbs = std::array::from_fn(|index| {
        let limb = &LIMBS[index];
        let pose = fall.limbs[index];
        let body = RigidBodyBuilder::dynamic()
            .pose(Pose::from_parts(pose.translation + offset, pose.rotation))
            .linvel(fall.velocities[index])
            .linear_damping(LINEAR_DAMPING_PER_SEC)
            .angular_damping(ANGULAR_DAMPING_PER_SEC);
        let (from, to, radius) = limb.capsule();
        let collider = ColliderBuilder::new(SharedShape::capsule(from, to, radius))
            .mass(limb.mass_kg())
            .friction(FRICTION)
            .restitution(RESTITUTION);
        let (body, _) = world.insert(body, collider);
        world.bodies[body].activation_mut().normalized_linear_threshold = SLEEP_SPEED;
        body
    });
    for (index, limb) in LIMBS.iter().enumerate() {
        if let Some(joint) = &limb.joint {
            let data = joint_data(joint, limb.anchor_in_parent(joint));
            world.impulse_joints.insert(limbs[joint.parent], limbs[index], data, true);
        }
    }
    limbs
}

fn joint_data(joint: &LimbJoint, anchor: Vector) -> GenericJoint {
    let locked = match joint.kind {
        JointKind::Hinge { .. } => JointAxesMask::LOCKED_REVOLUTE_AXES,
        JointKind::SwingTwist { .. } => JointAxesMask::LOCKED_SPHERICAL_AXES,
    };
    let builder = GenericJointBuilder::new(locked)
        .local_frame1(Pose::from_parts(anchor, joint.parent_frame()))
        .local_frame2(Pose::from_parts(Vector::ZERO, joint.child_frame()))
        .contacts_enabled(false);
    match joint.kind {
        JointKind::Hinge { max_bend_deg } => {
            builder.limits(JointAxis::AngX, [HINGE_MIN_DEG.to_radians(), max_bend_deg.to_radians()])
        }
        JointKind::SwingTwist { cone_deg, twist_deg } => builder
            .limits(JointAxis::AngX, [-twist_deg.to_radians(), twist_deg.to_radians()])
            .coupled_axes(JointAxesMask::ANG_Y | JointAxesMask::ANG_Z)
            .limits(JointAxis::AngY, [0.0, cone_deg.to_radians()]),
    }
    .build()
}

/// Every limb's pose at every tick.
pub type FallPoses = Vec<[Pose; LIMB_COUNT]>;

pub fn simulate_fall(fall: &Fall) -> FallPoses {
    let mut world = new_world();
    add_static_boxes(&mut world, fall, Vector::ZERO);
    let limbs = add_ragdoll(&mut world, fall, Vector::ZERO);
    (0..FALL_TICKS)
        .map(|_| {
            world.step();
            limbs.map(|limb| *world.bodies[limb].position())
        })
        .collect()
}
