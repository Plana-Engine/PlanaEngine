//! The eleven limbs of a ragdoll as bodies and joints.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::angle::Degrees;
use plana_core::math::{Quat, Vec3, WorldPosition, extract_rotation, safe_normalize};
use plana_core::string_id::StringId;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use rapier3d_f64::prelude::{
    ActiveEvents, CoefficientCombineRule, ColliderBuilder, GenericJoint, GenericJointBuilder,
    ImpulseJointHandle, JointAxesMask, JointAxis, Pose, QueryFilter, Ray, Real, RigidBodyBuilder,
    RigidBodyHandle, Rotation, SharedShape, Vector,
};

use crate::bodies::{Simulation, groups_of};
use crate::convert::{point, pose, position_of, quat_of, rotation, vector};
use crate::layers::{Layers, RAGDOLL_LAYER};
use crate::ragdoll::{LIMB_COUNT, Ragdoll, RagdollLimbPose, RagdollStart};
use crate::surface::SurfaceType;
use crate::tag::Tag;
use crate::walker::Presence;

const HIPS: usize = 0;
const CHEST: usize = 1;
const HEAD: usize = 2;
const LEFT_UPPER_ARM: usize = 3;
const RIGHT_UPPER_ARM: usize = 5;
const LEFT_UPPER_LEG: usize = 7;
const RIGHT_UPPER_LEG: usize = 9;

/// Neighbors that no joint connects, whose capsules overlap in many bodies.
const NEVER_COLLIDE: [[usize; 2]; 5] = [
    [HIPS, HEAD],
    [LEFT_UPPER_LEG, RIGHT_UPPER_LEG],
    [LEFT_UPPER_ARM, HIPS],
    [RIGHT_UPPER_ARM, HIPS],
    [LEFT_UPPER_ARM, RIGHT_UPPER_ARM],
];

/// With Rapier's own 0.05 every fifth ragdoll never sleeps.
const SLEEP_SPEED: Real = 0.2;

#[derive(Clone, Copy)]
enum Limits {
    /// The limb's axis stays inside a cone around the parent's axis and turns about itself up to the twist limit.
    SwingTwist {
        cone: fn(&Ragdoll) -> Degrees,
        twist: fn(&Ragdoll) -> Degrees,
    },
    Hinge {
        max_bend: fn(&Ragdoll) -> Degrees,
    },
}

/// Axes are in the T pose.
#[derive(Clone, Copy)]
struct LimbJoint {
    parent: usize,
    limits: Limits,
    parent_axis: Vec3,
    child_axis: Vec3,
    secondary_axis: Vec3,
}

/// Where a limb is in a body without bones, in the T pose.
struct Limb {
    bone: BoneId,
    fallback_bone: BoneId,
    end_bone: BoneId,
    start: Vec3,
    end: Vec3,
    mass_share: f32,
    radius_m: fn(&Ragdoll) -> f32,
    joint: Option<LimbJoint>,
}

const UP: Vec3 = Vec3::new(0.0, 1.0, 0.0);
const DOWN: Vec3 = Vec3::new(0.0, -1.0, 0.0);
const FORWARD: Vec3 = Vec3::new(0.0, 0.0, -1.0);
const RIGHT: Vec3 = Vec3::new(1.0, 0.0, 0.0);
const LEFT: Vec3 = Vec3::new(-1.0, 0.0, 0.0);

const SPINE: Limits = Limits::SwingTwist {
    cone: |it| it.spine_swing_limit_deg,
    twist: |it| it.spine_twist_deg,
};
const NECK: Limits = Limits::SwingTwist {
    cone: |it| it.neck_swing_limit_deg,
    twist: |it| it.neck_twist_deg,
};
const SHOULDER: Limits = Limits::SwingTwist {
    cone: |it| it.shoulder_swing_limit_deg,
    twist: |it| it.shoulder_twist_deg,
};
const HIP: Limits = Limits::SwingTwist {
    cone: |it| it.hip_swing_limit_deg,
    twist: |it| it.hip_twist_deg,
};
const ELBOW: Limits = Limits::Hinge {
    max_bend: |it| it.elbow_max_bend_deg,
};
const KNEE: Limits = Limits::Hinge {
    max_bend: |it| it.knee_max_bend_deg,
};

/// `parent_axis` is the middle of the cone, where the limb hangs at ease.
const fn swing_twist(
    parent: usize,
    limits: Limits,
    parent_axis: Vec3,
    child_axis: Vec3,
) -> LimbJoint {
    LimbJoint {
        parent,
        limits,
        parent_axis,
        child_axis,
        secondary_axis: FORWARD,
    }
}

const fn hinge(parent: usize, limits: Limits, axis: Vec3, secondary: Vec3) -> LimbJoint {
    LimbJoint {
        parent,
        limits,
        parent_axis: axis,
        child_axis: axis,
        secondary_axis: secondary,
    }
}

const fn upper_arm(side: f32, bone: BoneId, end_bone: BoneId) -> Limb {
    let outward = Vec3::new(side, 0.0, 0.0);
    let at_ease = Vec3::new(side * 0.766_044_4, -0.642_787_6, 0.0);
    Limb {
        bone,
        fallback_bone: bone,
        end_bone,
        start: Vec3::new(side * 0.18, 1.44, 0.0),
        end: Vec3::new(side * 0.46, 1.44, 0.0),
        mass_share: 0.05,
        radius_m: |it| it.upper_arm_radius_m,
        joint: Some(swing_twist(CHEST, SHOULDER, at_ease, outward)),
    }
}

const fn lower_arm(parent: usize, axis: Vec3, outward: Vec3, bone: BoneId, end: BoneId) -> Limb {
    Limb {
        bone,
        fallback_bone: bone,
        end_bone: end,
        start: Vec3::new(outward.x * 0.46, 1.44, 0.0),
        end: Vec3::new(outward.x * 0.72, 1.44, 0.0),
        mass_share: 0.03,
        radius_m: |it| it.lower_arm_radius_m,
        joint: Some(hinge(parent, ELBOW, axis, outward)),
    }
}

const fn upper_leg(x: f32, bone: BoneId, end_bone: BoneId) -> Limb {
    let at_ease = Vec3::new(0.0, -0.906_307_8, -0.422_618_27);
    Limb {
        bone,
        fallback_bone: bone,
        end_bone,
        start: Vec3::new(x, 0.92, 0.0),
        end: Vec3::new(x, 0.50, 0.0),
        mass_share: 0.09,
        radius_m: |it| it.upper_leg_radius_m,
        joint: Some(swing_twist(HIPS, HIP, at_ease, DOWN)),
    }
}

const fn lower_leg(parent: usize, x: f32, bone: BoneId, end_bone: BoneId) -> Limb {
    Limb {
        bone,
        fallback_bone: bone,
        end_bone,
        start: Vec3::new(x, 0.50, 0.0),
        end: Vec3::new(x, 0.08, 0.0),
        mass_share: 0.06,
        radius_m: |it| it.lower_leg_radius_m,
        joint: Some(hinge(parent, KNEE, LEFT, DOWN)),
    }
}

/// A parent stands before its children.
const LIMBS: [Limb; LIMB_COUNT] = [
    Limb {
        bone: BoneId::Hips,
        fallback_bone: BoneId::Hips,
        end_bone: BoneId::Chest,
        start: Vec3::new(0.0, 0.94, 0.0),
        end: Vec3::new(0.0, 1.18, 0.0),
        mass_share: 0.20,
        radius_m: |it| it.pelvis_radius_m,
        joint: None,
    },
    Limb {
        bone: BoneId::Chest,
        fallback_bone: BoneId::Spine,
        end_bone: BoneId::Head,
        start: Vec3::new(0.0, 1.18, 0.0),
        end: Vec3::new(0.0, 1.50, 0.0),
        mass_share: 0.26,
        radius_m: |it| it.torso_radius_m,
        joint: Some(swing_twist(
            HIPS,
            SPINE,
            Vec3::new(0.0, 0.990_268_05, -0.139_173_1),
            UP,
        )),
    },
    Limb {
        bone: BoneId::Head,
        fallback_bone: BoneId::Neck,
        end_bone: BoneId::Head,
        start: Vec3::new(0.0, 1.50, 0.0),
        end: Vec3::new(0.0, 1.72, 0.0),
        mass_share: 0.08,
        radius_m: |it| it.head_radius_m,
        joint: Some(swing_twist(CHEST, NECK, UP, UP)),
    },
    upper_arm(-1.0, BoneId::LeftUpperArm, BoneId::LeftLowerArm),
    lower_arm(
        LEFT_UPPER_ARM,
        DOWN,
        LEFT,
        BoneId::LeftLowerArm,
        BoneId::LeftHand,
    ),
    upper_arm(1.0, BoneId::RightUpperArm, BoneId::RightLowerArm),
    lower_arm(
        RIGHT_UPPER_ARM,
        UP,
        RIGHT,
        BoneId::RightLowerArm,
        BoneId::RightHand,
    ),
    upper_leg(-0.10, BoneId::LeftUpperLeg, BoneId::LeftLowerLeg),
    lower_leg(
        LEFT_UPPER_LEG,
        -0.10,
        BoneId::LeftLowerLeg,
        BoneId::LeftFoot,
    ),
    upper_leg(0.10, BoneId::RightUpperLeg, BoneId::RightLowerLeg),
    lower_leg(
        RIGHT_UPPER_LEG,
        0.10,
        BoneId::RightLowerLeg,
        BoneId::RightFoot,
    ),
];

fn mass_kg(ragdoll: &Ragdoll, limb: &Limb) -> f32 {
    (ragdoll.total_mass_kg * limb.mass_share).max(0.5)
}

fn total_mass_kg(ragdoll: &Ragdoll) -> f32 {
    LIMBS.iter().map(|limb| mass_kg(ragdoll, limb)).sum()
}

/// X runs along the axis.
fn frame_along(axis: Vec3, secondary: Vec3) -> Rotation {
    let x = vector(axis).normalize();
    let secondary = vector(secondary);
    let y = (secondary - x * secondary.dot(x)).normalize();
    Rotation::from_mat3(&rapier3d_f64::math::Matrix::from_cols(x, y, x.cross(y)))
}

/// A limb of a posed body, in the world.
#[derive(Clone, Copy)]
struct PosedLimb {
    joint: Option<u32>,
    start: WorldPosition,
    end: WorldPosition,
    rotation: Quat,
    t_pose_rotation: Quat,
}

fn pose_limbs(start: &RagdollStart) -> [PosedLimb; LIMB_COUNT] {
    let matrices = start.model_matrices;
    let joint_of = |bone: BoneId| {
        let joint = start.avatar.and_then(|avatar| avatar.joint_index(bone));
        joint.filter(|joint| (*joint as usize) < matrices.len())
    };
    let scale = scale_of(start.transform);
    let place = |joint: u32| matrices[joint as usize].w_axis.truncate() * scale;
    let to_world = start.transform.rotation.normalize();
    let in_world = |at: Vec3| start.transform.position.translated(to_world * at);
    std::array::from_fn(|index| {
        let limb = &LIMBS[index];
        let default_span = (limb.end - limb.start) * scale;
        let found = [limb.bone, limb.fallback_bone]
            .into_iter()
            .find_map(|bone| Some((joint_of(bone)?, bone)));
        let Some((joint, bone)) = found else {
            let from = limb.start * scale;
            return PosedLimb {
                joint: None,
                start: in_world(from),
                end: in_world(from + default_span),
                rotation: to_world,
                t_pose_rotation: Quat::IDENTITY,
            };
        };
        let t_pose_rotation = t_pose_rotation(start.avatar, bone);
        let from = place(joint);
        let rotation = extract_rotation(&matrices[joint as usize]);
        let from_t_pose = (rotation * t_pose_rotation.inverse()).normalize();
        let end_joint = joint_of(limb.end_bone).filter(|end| *end != joint);
        let to = match end_joint {
            _ if index == HEAD => from + from_t_pose * Vec3::new(0.0, 0.21 * scale.y, 0.0),
            Some(end) => place(end),
            None => from + from_t_pose * default_span,
        };
        PosedLimb {
            joint: Some(joint),
            start: in_world(from),
            end: in_world(to),
            rotation: (to_world * rotation).normalize(),
            t_pose_rotation,
        }
    })
}

fn t_pose_rotation(avatar: Option<&Avatar>, bone: BoneId) -> Quat {
    avatar.map_or(Quat::IDENTITY, |avatar| {
        avatar.bone(bone).t_pose_model_rotation
    })
}

fn scale_of(transform: &Transform) -> Vec3 {
    transform.scale.abs().max(Vec3::splat(0.01))
}

impl PosedLimb {
    /// From its start to its end in the space of its body.
    fn capsule(&self, radius_m: f32) -> SharedShape {
        const MIN_RADIUS_M: f32 = 0.025;
        const MIN_HALF_LENGTH_M: f32 = 0.008;
        let radius = radius_m.max(MIN_RADIUS_M);
        let span = self.rotation.inverse() * self.end.offset_from(self.start).as_vec3();
        let half = (0.5 * (span.length() - 2.0 * radius)).max(MIN_HALF_LENGTH_M);
        let along = safe_normalize(span, Vec3::Y) * half;
        let middle = span * 0.5;
        SharedShape::capsule(
            vector(middle - along),
            vector(middle + along),
            radius.into(),
        )
    }
}

fn radians(angle: Degrees) -> Real {
    Real::from(angle.0).to_radians()
}

impl LimbJoint {
    fn new_joint(&self, limb: &PosedLimb, parent: &PosedLimb, ragdoll: &Ragdoll) -> GenericJoint {
        let anchor =
            rotation(parent.rotation).inverse() * (point(limb.start) - point(parent.start));
        let frame = |axis: Vec3, body: &PosedLimb| {
            rotation(body.t_pose_rotation).inverse() * frame_along(axis, self.secondary_axis)
        };
        let axes = match self.limits {
            Limits::Hinge { .. } => JointAxesMask::LOCKED_REVOLUTE_AXES,
            Limits::SwingTwist { .. } => JointAxesMask::LOCKED_SPHERICAL_AXES,
        };
        let mut joint = GenericJointBuilder::new(axes)
            .local_frame1(Pose::from_parts(anchor, frame(self.parent_axis, parent)))
            .local_frame2(Pose::from_parts(Vector::ZERO, frame(self.child_axis, limb)))
            .contacts_enabled(false)
            .build();
        self.set_limits(&mut joint, ragdoll);
        joint
    }

    fn set_limits(&self, joint: &mut GenericJoint, ragdoll: &Ragdoll) {
        match self.limits {
            Limits::Hinge { max_bend } => {
                let limits = [
                    radians(ragdoll.hinge_min_angle_deg),
                    radians(max_bend(ragdoll)),
                ];
                joint.set_limits(JointAxis::AngX, limits);
            }
            Limits::SwingTwist { cone, twist } => {
                let twist = radians(twist(ragdoll));
                joint.coupled_axes = JointAxesMask::ANG_Y | JointAxesMask::ANG_Z;
                joint.set_limits(JointAxis::AngX, [-twist, twist]);
                joint.set_limits(JointAxis::AngY, [0.0, radians(cone(ragdoll))]);
            }
        }
    }

    /// Slows every turn of the limb with up to its torque. A joint of its own, because Rapier has no motor for the
    /// coupled axes of a cone.
    fn friction(&self, ragdoll: &Ragdoll) -> GenericJoint {
        const DAMPING: Real = 1.0e3;
        let torque_nm = ragdoll.joint_max_friction_torque_nm
            * match self.limits {
                Limits::Hinge { .. } => ragdoll.hinge_friction_scale,
                Limits::SwingTwist { .. } => 1.0,
            };
        let mut joint = unconnected();
        for axis in [JointAxis::AngX, JointAxis::AngY, JointAxis::AngZ] {
            joint.set_motor_velocity(axis, 0.0, DAMPING);
            joint.set_motor_max_force(axis, torque_nm.into());
        }
        joint
    }
}

/// Holds nothing; two limbs with it do not collide.
fn unconnected() -> GenericJoint {
    let joint = GenericJointBuilder::new(JointAxesMask::empty());
    joint.contacts_enabled(false).build()
}

#[derive(Clone)]
struct JointHandles {
    limits: ImpulseJointHandle,
    friction: ImpulseJointHandle,
}

#[derive(Clone)]
pub(crate) struct ActiveRagdoll {
    pub component: Ragdoll,
    pub limbs: [RigidBodyHandle; LIMB_COUNT],
    pub poses: [RagdollLimbPose; LIMB_COUNT],
    joints: [Option<JointHandles>; LIMB_COUNT],
    hips_t_pose_rotation: Quat,
}

/// How the limbs move.
#[derive(Clone, Copy, Debug)]
pub(crate) struct RagdollMotion {
    pub max_speed_mps: f32,
    /// A root mean square over the mass of all limbs, turning included.
    pub mass_speed_mps: f32,
    pub pelvis_velocity_mps: Vec3,
    pub is_asleep: bool,
}

impl ActiveRagdoll {
    pub fn hips(&self) -> &RagdollLimbPose {
        &self.poses[HIPS]
    }

    pub fn pelvis_forward(&self) -> Vec3 {
        let turned = self.hips().rotation * self.hips_t_pose_rotation.inverse();
        turned.normalize() * Vec3::NEG_Z
    }

    pub fn spine(&self) -> Vec3 {
        let chest = self.poses[CHEST].position;
        chest.offset_from(self.hips().position).as_vec3()
    }
}

/// The speed a push gives every limb. Shares by mass start them all at one speed, so that a push does not spin the body
/// or fling the arms; the torso takes a part of the push for itself.
fn pushed_mps(ragdoll: &Ragdoll, impulse_ns: Vec3) -> [Vec3; LIMB_COUNT] {
    let of_torso = ragdoll.torso_impulse_fraction;
    let torso_kg = mass_kg(ragdoll, &LIMBS[HIPS]) + mass_kg(ragdoll, &LIMBS[CHEST]);
    let whole = impulse_ns * ((1.0 - of_torso) / total_mass_kg(ragdoll));
    let torso = impulse_ns * (of_torso / torso_kg);
    std::array::from_fn(|limb| {
        if limb == HIPS || limb == CHEST {
            whole + torso
        } else {
            whole
        }
    })
}

impl Simulation {
    pub(crate) fn add_ragdoll(&mut self, start: &RagdollStart, layers: &Layers) {
        self.remove_ragdoll(start.entity);
        let ragdoll = start.ragdoll;
        let posed = pose_limbs(start);
        let pushed_mps = pushed_mps(ragdoll, start.impulse_ns);
        let scale = scale_of(start.transform);
        let layer = layers.index_of(StringId::new(RAGDOLL_LAYER));
        let tag = Tag {
            entity: start.entity,
            surface: SurfaceType::Character,
        };
        let groups = groups_of(layers, layer, false);
        let radii_m = LIMBS.each_ref().map(|limb| {
            let radius_m = (limb.radius_m)(ragdoll);
            radius_m * scale.x.max(scale.z)
        });
        let walls = QueryFilter::only_fixed().exclude_sensors().groups(groups);
        let starts: [WorldPosition; LIMB_COUNT] = std::array::from_fn(|index| {
            let limb = &posed[index];
            let out = self.way_out_of_walls(posed[HIPS].start, limb, radii_m[index], walls);
            limb.start.translated(out)
        });
        let limbs = std::array::from_fn(|index| {
            let (limb, posed) = (&LIMBS[index], &posed[index]);
            let body = RigidBodyBuilder::dynamic()
                .pose(pose(starts[index], posed.rotation))
                .linvel(vector(start.velocity_mps + pushed_mps[index]))
                .linear_damping(ragdoll.linear_damping_per_sec.into())
                .angular_damping(ragdoll.angular_damping_per_sec.into())
                .ccd_enabled(true);
            let collider = ColliderBuilder::new(posed.capsule(radii_m[index]))
                .user_data(tag.to_bits())
                .collision_groups(groups)
                .mass(mass_kg(ragdoll, limb).into())
                .friction(ragdoll.friction.into())
                .friction_combine_rule(CoefficientCombineRule::GeometricMean)
                .restitution(ragdoll.restitution.into())
                .restitution_combine_rule(CoefficientCombineRule::Max)
                .active_events(ActiveEvents::COLLISION_EVENTS);
            let (body, collider) = self.rapier.insert(body, collider);
            let sleep = self.rapier.bodies[body].activation_mut();
            sleep.normalized_linear_threshold = SLEEP_SPEED;
            self.show_to_queries(collider);
            body
        });
        let joints = std::array::from_fn(|index| {
            let joint = LIMBS[index].joint.as_ref()?;
            let limits = joint.new_joint(&posed[index], &posed[joint.parent], ragdoll);
            let (parent, limb) = (limbs[joint.parent], limbs[index]);
            let friction = joint.friction(ragdoll);
            let joints = &mut self.rapier.impulse_joints;
            Some(JointHandles {
                limits: joints.insert(parent, limb, limits, true),
                friction: joints.insert(parent, limb, friction, true),
            })
        });
        for [first, second] in NEVER_COLLIDE {
            let joints = &mut self.rapier.impulse_joints;
            joints.insert(limbs[first], limbs[second], unconnected(), true);
        }
        let poses = std::array::from_fn(|index| RagdollLimbPose {
            bone: LIMBS[index].bone,
            joint: posed[index].joint,
            position: starts[index],
            rotation: posed[index].rotation,
        });
        let active = ActiveRagdoll {
            component: ragdoll.clone(),
            limbs,
            poses,
            joints,
            hips_t_pose_rotation: t_pose_rotation(start.avatar, BoneId::Hips),
        };
        self.ragdolls.insert(start.entity, active);
        self.started_ragdolls
            .insert(start.entity, start.velocity_mps);
        self.edit_character(start.entity, |character| {
            character.presence = Presence::Fallen;
        });
    }

    /// An animation holds an arm through a wall; left there, the body would hang on it. The joints pull a limb that was
    /// moved out back to the body.
    fn way_out_of_walls(
        &self,
        pelvis: WorldPosition,
        limb: &PosedLimb,
        radius_m: f32,
        walls: QueryFilter,
    ) -> Vec3 {
        let bodies = self.rapier.query_pipeline_with_filter(walls);
        let mut out = Vec3::ZERO;
        for tip in [limb.start, limb.end] {
            let tip = tip.translated(out);
            let to_tip = vector(tip.offset_from(pelvis).as_vec3());
            let ray = Ray::new(point(pelvis), to_tip);
            if let Some((_, hit)) = bodies.cast_ray_and_get_normal(&ray, 1.0, true) {
                let depth_m = (1.0 - hit.time_of_impact) * -to_tip.dot(hit.normal);
                out += hit.normal.as_vec3() * (depth_m as f32 + radius_m);
            }
        }
        out
    }

    pub(crate) fn remove_ragdoll(&mut self, entity: EntityId) {
        let Some(ragdoll) = self.ragdolls.remove(&entity) else {
            return;
        };
        for limb in ragdoll.limbs {
            self.rapier.remove_body(limb);
        }
    }

    /// Takes over what changed in the component.
    pub(crate) fn update_ragdoll(&mut self, entity: EntityId, component: &Ragdoll) {
        let Some(ragdoll) = self.ragdolls.get_mut(&entity) else {
            return;
        };
        if ragdoll.component == *component {
            return;
        }
        ragdoll.component = component.clone();
        let rapier = &mut self.rapier;
        for (index, limb) in LIMBS.iter().enumerate() {
            let body = &mut rapier.bodies[ragdoll.limbs[index]];
            body.set_linear_damping(component.linear_damping_per_sec.into());
            body.set_angular_damping(component.angular_damping_per_sec.into());
            for collider in body.colliders() {
                let collider = &mut rapier.colliders[*collider];
                collider.set_friction(component.friction.into());
                collider.set_restitution(component.restitution.into());
                collider.set_mass(mass_kg(component, limb).into());
            }
            if let (Some(joint), Some(handles)) = (&limb.joint, &ragdoll.joints[index]) {
                let joints = &mut rapier.impulse_joints;
                if let Some(limits) = joints.get_mut(handles.limits, true) {
                    joint.set_limits(&mut limits.data, component);
                }
                if let Some(friction) = joints.get_mut(handles.friction, true) {
                    friction.data = joint.friction(component);
                }
            }
        }
    }

    /// Reads where the limbs are after a step.
    pub(crate) fn read_limbs(&mut self, entity: EntityId) -> Option<RagdollMotion> {
        let ragdoll = self.ragdolls.get_mut(&entity)?;
        let limbs = ragdoll.limbs.map(|limb| &self.rapier.bodies[limb]);
        for (pose, limb) in ragdoll.poses.iter_mut().zip(limbs) {
            pose.position = position_of(limb.translation());
            pose.rotation = quat_of(limb.rotation());
        }
        let energy_j: Real = limbs.iter().map(|limb| limb.kinetic_energy()).sum();
        let mass_kg: Real = limbs.iter().map(|limb| limb.mass()).sum();
        let speeds = limbs.iter().map(|limb| limb.linvel().length());
        Some(RagdollMotion {
            max_speed_mps: speeds.fold(0.0, Real::max) as f32,
            mass_speed_mps: (2.0 * energy_j / mass_kg).sqrt() as f32,
            pelvis_velocity_mps: limbs[HIPS].linvel().as_vec3(),
            is_asleep: limbs.iter().all(|limb| limb.is_sleeping()),
        })
    }

    pub(crate) fn push_ragdoll(&mut self, entity: EntityId, impulse_ns: Vec3) -> bool {
        let Some(ragdoll) = self.ragdolls.get(&entity) else {
            return false;
        };
        let speed_mps = vector(impulse_ns * (1.0 / total_mass_kg(&ragdoll.component)));
        for limb in ragdoll.limbs {
            let limb = &mut self.rapier.bodies[limb];
            limb.apply_impulse(speed_mps * limb.mass(), true);
        }
        true
    }

    /// Brings a body whose place another machine decides back to that place, which is `away_m` from here and moves
    /// `faster_mps` than it, along the ground and without a visible jolt.
    pub(crate) fn pull_ragdoll(
        &mut self,
        entity: EntityId,
        (away_m, faster_mps): (Vec3, Vec3),
        delta_sec: f32,
    ) {
        /// Further apart something holds it, such as a wall that it fell on the other side of.
        const LOST_M: f32 = 1.5;
        const CLOSE_M: f32 = 0.05;
        const PULL_PER_SEC: f32 = 10.0;
        const MAX_PULL_MPS2: f32 = 60.0;
        let Some(ragdoll) = self.ragdolls.get(&entity) else {
            return;
        };
        let along_ground = |it: Vec3| Vec3::new(it.x, 0.0, it.z);
        let limbs = ragdoll.limbs;
        if away_m.length() > LOST_M {
            for limb in limbs {
                let limb = &mut self.rapier.bodies[limb];
                let place = limb.translation() + vector(away_m);
                limb.set_translation(place, true);
            }
        } else if along_ground(away_m).length() > CLOSE_M {
            let spring = along_ground(away_m) * PULL_PER_SEC.powi(2);
            let damping = along_ground(faster_mps) * (2.0 * PULL_PER_SEC);
            let pull_mps2 = (spring + damping).clamp_length_max(MAX_PULL_MPS2);
            for limb in limbs {
                let limb = &mut self.rapier.bodies[limb];
                limb.apply_impulse(vector(pull_mps2 * delta_sec) * limb.mass(), true);
            }
        }
    }
}
