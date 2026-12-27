//! A ragdoll in Rapier.

use crate::humanoid::{
    ANGULAR_DAMPING_PER_SEC, FRICTION, HINGE_FRICTION_NM, HINGE_MIN_DEG, JOINT_FRICTION_NM, JointKind, LIMB_COUNT,
    LIMBS, LINEAR_DAMPING_PER_SEC, LimbJoint, RESTITUTION, limbs_collide,
};
use crate::rapier::prelude::*;
use crate::starts::{FALL_TICKS, Fall, StaticBox, TICKS_PER_SEC};

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum TwistLimit {
    /// Rapier's own row holds the twist around the parent's axis. With the limb swung far out, the limb slips past it.
    AroundParentAxis,
    /// A joint of its own holds it around the axis halfway between parent and child, set anew before every step.
    AroundHalfwayAxis,
}

#[derive(Clone, Copy, Debug)]
pub struct RagdollSettings {
    /// Contacts are made ahead up to this far along a limb's way.
    pub contacts_ahead_m: Real,
    /// Rounds of the solver for the ragdoll's limbs only, on top of the world's own.
    pub additional_iterations: usize,
    pub joint_friction: bool,
    pub twist: TwistLimit,
}

#[derive(Clone, Copy, Debug)]
pub struct WorldSettings {
    pub iterations: usize,
    pub internal_iterations: usize,
    pub warmstart_joints: bool,
}

impl RagdollSettings {
    /// What the comparison with Jolt came to (README.md).
    pub fn recommended() -> Self {
        Self {
            contacts_ahead_m: 1.0,
            additional_iterations: 4,
            joint_friction: true,
            twist: TwistLimit::AroundHalfwayAxis,
        }
    }
}

impl Default for WorldSettings {
    fn default() -> Self {
        let rapier = IntegrationParameters::default();
        Self {
            iterations: rapier.num_solver_iterations,
            internal_iterations: rapier.num_internal_pgs_iterations,
            warmstart_joints: rapier.warmstart_joints,
        }
    }
}

pub fn new_world(settings: WorldSettings) -> PhysicsWorld {
    let mut world = PhysicsWorld::new();
    world.integration_parameters = IntegrationParameters {
        dt: 1.0 / TICKS_PER_SEC as Real,
        num_solver_iterations: settings.iterations,
        num_internal_pgs_iterations: settings.internal_iterations,
        warmstart_joints: settings.warmstart_joints,
        ..IntegrationParameters::default()
    };
    world
}

/// Which ragdoll a collider belongs to and which limb it is; 0 is no limb.
fn limb_tag(ragdoll: u32, limb: usize) -> u128 {
    (u128::from(ragdoll) + 1) << 8 | limb as u128
}

pub struct RagdollHooks;

impl PhysicsHooks for RagdollHooks {
    fn filter_contact_pair(&self, context: &PairFilterContext) -> Option<SolverFlags> {
        let tag = |collider: ColliderHandle| context.colliders[collider].user_data;
        let (a, b) = (tag(context.collider1), tag(context.collider2));
        // Rapier also asks before it stops a fast body at its first impact. A limb that stops there while the others move
        // on tears its joint for a tick, so limbs rely on the contacts made ahead instead.
        let limb_is_swept = [(a, context.rigid_body1), (b, context.rigid_body2)].into_iter().any(|(tag, body)| {
            let body = body.filter(|_| tag != 0).map(|body| &context.bodies[body]);
            body.is_some_and(|body| body.position() != body.next_position())
        });
        if limb_is_swept {
            return None;
        }
        let same_ragdoll = a >> 8 != 0 && a >> 8 == b >> 8;
        let collide = !same_ragdoll || limbs_collide((a & 0xFF) as usize, (b & 0xFF) as usize);
        collide.then_some(SolverFlags::default())
    }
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

#[derive(Clone, Debug)]
pub struct Ragdoll {
    pub limbs: [RigidBodyHandle; LIMB_COUNT],
    twist_joints: Vec<(usize, ImpulseJointHandle)>,
}

pub fn add_ragdoll(
    world: &mut PhysicsWorld,
    id: u32,
    fall: &Fall,
    offset: Vector,
    settings: RagdollSettings,
) -> Ragdoll {
    let limbs: [RigidBodyHandle; LIMB_COUNT] = std::array::from_fn(|index| {
        let limb = &LIMBS[index];
        let pose = fall.limbs[index];
        let body = RigidBodyBuilder::dynamic()
            .pose(Pose::from_parts(pose.translation + offset, pose.rotation))
            .linvel(fall.velocities[index])
            .linear_damping(LINEAR_DAMPING_PER_SEC)
            .angular_damping(ANGULAR_DAMPING_PER_SEC)
            .additional_solver_iterations(settings.additional_iterations)
            .can_sleep(false)
            .soft_ccd_prediction(settings.contacts_ahead_m);
        let (from, to, radius) = limb.capsule();
        let collider = ColliderBuilder::new(SharedShape::capsule(from, to, radius))
            .mass(limb.mass_kg())
            .friction(FRICTION)
            .restitution(RESTITUTION)
            .active_hooks(ActiveHooks::FILTER_CONTACT_PAIRS)
            .user_data(limb_tag(id, index));
        world.insert(body, collider).0
    });
    let mut ragdoll = Ragdoll { limbs, twist_joints: Vec::new() };
    for (index, limb) in LIMBS.iter().enumerate() {
        if let Some(joint) = &limb.joint {
            ragdoll.connect(world, index, joint, limb.anchor_in_parent(joint), settings);
        }
    }
    ragdoll
}

fn with_friction(builder: &GenericJointBuilder, axis: JointAxis, torque_nm: Real) -> GenericJointBuilder {
    (*builder)
        .motor_model(axis, MotorModel::ForceBased)
        .motor_velocity(axis, 0.0, 1.0e3)
        .motor_max_force(axis, torque_nm)
}

impl Ragdoll {
    fn connect(
        &mut self,
        world: &mut PhysicsWorld,
        child: usize,
        joint: &LimbJoint,
        anchor: Vector,
        settings: RagdollSettings,
    ) {
        let framed = |locked: JointAxesMask| {
            GenericJointBuilder::new(locked)
                .local_frame1(Pose::from_parts(anchor, joint.parent_frame()))
                .local_frame2(Pose::from_parts(Vector::ZERO, joint.child_frame()))
                .contacts_enabled(false)
        };
        let mut insert = |builder: GenericJointBuilder| {
            world.impulse_joints.insert(self.limbs[joint.parent], self.limbs[child], builder.build(), true)
        };
        match joint.kind {
            JointKind::Hinge { max_bend_deg } => {
                let limits = [HINGE_MIN_DEG.to_radians(), max_bend_deg.to_radians()];
                let mut hinge = framed(JointAxesMask::LOCKED_REVOLUTE_AXES).limits(JointAxis::AngX, limits);
                if settings.joint_friction {
                    hinge = with_friction(&hinge, JointAxis::AngX, HINGE_FRICTION_NM);
                }
                insert(hinge);
            }
            JointKind::SwingTwist { cone_deg, twist_deg } => {
                let twist = twist_deg.to_radians();
                let mut ball = framed(JointAxesMask::LOCKED_SPHERICAL_AXES)
                    .coupled_axes(JointAxesMask::ANG_Y | JointAxesMask::ANG_Z)
                    .limits(JointAxis::AngY, [0.0, cone_deg.to_radians()]);
                // Rapier has no motors on coupled axes, so the friction needs a second joint in any case.
                let mut second = framed(JointAxesMask::empty());
                match settings.twist {
                    TwistLimit::AroundParentAxis => ball = ball.limits(JointAxis::AngX, [-twist, twist]),
                    TwistLimit::AroundHalfwayAxis => second = second.limits(JointAxis::AngX, [-twist, twist]),
                }
                if settings.joint_friction {
                    second = [JointAxis::AngX, JointAxis::AngY, JointAxis::AngZ]
                        .into_iter()
                        .fold(second, |second, axis| with_friction(&second, axis, JOINT_FRICTION_NM));
                }
                insert(ball);
                let second = insert(second);
                if settings.twist == TwistLimit::AroundHalfwayAxis {
                    self.twist_joints.push((child, second));
                }
            }
        }
    }

    /// Before every step: turns the twist joints to the axis halfway between parent and child.
    pub fn follow_swing(&self, world: &mut PhysicsWorld) {
        for (child, handle) in &self.twist_joints {
            let Some(joint) = &LIMBS[*child].joint else { continue };
            let turn_of = |limb: usize| world.bodies[self.limbs[limb]].position().rotation;
            let (parent_frame, child_frame) = (joint.parent_frame(), joint.child_frame());
            let turn = (turn_of(joint.parent) * parent_frame).inverse() * turn_of(*child) * child_frame;
            let twist = Rotation::from_xyzw(turn.x, 0.0, 0.0, turn.w).normalize();
            let swing = turn * twist.inverse();
            let half_swing = Rotation::from_xyzw(swing.x, swing.y, swing.z, swing.w + 1.0).normalize();
            if let Some(joint) = world.impulse_joints.get_mut(*handle, false) {
                joint.data.local_frame1.rotation = parent_frame * half_swing;
                joint.data.local_frame2.rotation = child_frame * twist.inverse() * half_swing.inverse() * twist;
            }
        }
    }
}

/// Every limb's pose at every tick.
pub type FallPoses = Vec<[Pose; LIMB_COUNT]>;

pub fn simulate_fall(fall: &Fall, world_settings: WorldSettings, settings: RagdollSettings) -> FallPoses {
    let mut world = new_world(world_settings);
    add_static_boxes(&mut world, fall, Vector::ZERO);
    let ragdoll = add_ragdoll(&mut world, 0, fall, Vector::ZERO, settings);
    (0..FALL_TICKS)
        .map(|_| {
            ragdoll.follow_swing(&mut world);
            world.step_with_events(&RagdollHooks, &());
            ragdoll.limbs.map(|limb| *world.bodies[limb].position())
        })
        .collect()
}
