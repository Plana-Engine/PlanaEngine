//! The same input as in `cpp/pose.cpp`, with the Rust engine: how far each result is from what the C++ program wrote.

use plana_anim::arm_clearance::ArmClearanceRig;
use plana_anim::locomotion_adjustment::{
    CrouchSettings, FootLockSettings, FootPhase, LandingSettings, LeanSettings, Leg,
    LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints, StrideWarpingSettings,
};
use plana_anim::mmd_rig_solver::{MmdSolveScratch, solve_mmd_rig};
use plana_anim::pose::{
    JointTransform, PoseEdit, bind_pose, compute_model_matrices, compute_skinning_matrices,
};
use plana_anim::spring_bone::{SpringBoneSim, SpringBoneStep, SpringBoneTuning, SwungPose};
use plana_anim::spring_bone_rig::SpringBoneRig;
use plana_anim::two_bone_ik::{
    Bend, EndGoal, LookAtIk, TwoBoneIk, solve_look_at, solve_two_bone_ik,
};
use plana_asset::humanoid::{Avatar, BodyShape, BoneId};
use plana_asset::mmd_rig::{Append, IkChain, IkLink};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::spring_bones::{
    Collider, ColliderGroup, Spring, SpringBoneSet, SpringJoint, Swing,
};
use plana_core::math::{Mat3, Mat4, Quat, Vec2, Vec3};
use std::collections::BTreeMap;
use std::f32::consts::{PI, TAU};
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::process::ExitCode;

const MAX_DISTANCE_M: f32 = 1e-3;
const MAX_TURN_DEG: f32 = 0.1;
const MAX_RELATIVE: f32 = 1e-4;
/// Below this a number is compared as if it were this large: 1e-4 of it is 0.1 mm or 0.006 degrees.
const SMALLEST_NUMBER: f32 = 1.0;

struct Random(u64);

impl Random {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }
    fn within(&mut self, low: f32, high: f32) -> f32 {
        low + (high - low) * ((self.next() >> 40) as f32 / 16_777_216.0)
    }
    fn one_in(&mut self, count: u64) -> bool {
        self.next().is_multiple_of(count)
    }
    fn one_in_or(&mut self, count: u64, low: f32, high: f32, otherwise: f32) -> f32 {
        if self.one_in(count) {
            self.within(low, high)
        } else {
            otherwise
        }
    }
    fn vector(&mut self, reach: f32) -> Vec3 {
        Vec3::new(
            self.within(-reach, reach),
            self.within(-reach, reach),
            self.within(-reach, reach),
        )
    }
    fn turn(&mut self, reach: f32) -> Quat {
        let axis = self.vector(reach);
        turn(axis.x, axis.y, axis.z)
    }
}

fn turn(x: f32, y: f32, z: f32) -> Quat {
    Quat::from_xyzw([x, y, z, 1.0]).normalize()
}

#[derive(Default)]
struct Spread {
    lines: usize,
    lines_off: usize,
    first_off: String,
    distance_m: f32,
    turn_deg: f32,
    relative: f32,
}

struct Comparison {
    lines: std::io::Lines<BufReader<File>>,
    case: String,
    spreads: BTreeMap<String, Spread>,
}

impl Comparison {
    fn expected(&mut self, label: &str, count: usize) -> Vec<f32> {
        let line = self
            .lines
            .next()
            .expect("the C++ program wrote less")
            .expect("the file can be read");
        let mut words = line.split(' ');
        assert_eq!(words.next(), Some(label), "the C++ program wrote this next");
        let values: Vec<f32> = words.map(|word| word.parse().expect("a number")).collect();
        assert_eq!(values.len(), count, "numbers of {label} in {}", self.case);
        values
    }

    fn record(&mut self, label: &str, distance_m: f32, turn_deg: f32, relative: f32) {
        let spread = self.spreads.entry(label.to_owned()).or_default();
        spread.lines += 1;
        // Written so that a NaN is off.
        let near =
            distance_m <= MAX_DISTANCE_M && turn_deg <= MAX_TURN_DEG && relative <= MAX_RELATIVE;
        if !near {
            spread.lines_off += 1;
            if spread.first_off.is_empty() {
                spread.first_off.clone_from(&self.case);
            }
        }
        spread.distance_m = spread.distance_m.max(distance_m);
        spread.turn_deg = spread.turn_deg.max(turn_deg);
        spread.relative = spread.relative.max(relative);
    }

    fn numbers(&mut self, label: &str, values: &[f32]) {
        let expected = self.expected(label, values.len());
        let relative = std::iter::zip(values, &expected)
            .map(|(value, expected)| (value - expected).abs() / expected.abs().max(SMALLEST_NUMBER))
            .fold(0.0, f32::max);
        self.record(label, 0.0, 0.0, relative);
    }

    fn matrices(&mut self, label: &str, matrices: &[Mat4]) {
        let expected = self.expected(label, matrices.len() * 12);
        let (mut distance_m, mut turn_deg) = (0.0_f32, 0.0_f32);
        for (matrix, expected) in std::iter::zip(matrices, expected.as_chunks::<12>().0) {
            let column = |index: usize| {
                Vec3::new(
                    expected[index * 3],
                    expected[index * 3 + 1],
                    expected[index * 3 + 2],
                )
            };
            distance_m = distance_m.max((matrix.0[3].xyz() - column(3)).length());
            for (axis, own) in matrix.0[..3].iter().enumerate() {
                let (own, other) = (own.xyz(), column(axis));
                let turned = own.cross(other).length().atan2(own.dot(other));
                turn_deg = turn_deg.max(turned.to_degrees());
            }
        }
        self.record(label, distance_m, turn_deg, 0.0);
    }

    /// Prints every spread. True when all are within the tolerance.
    fn report(&self) -> bool {
        println!(
            "{:<28}{:>9}{:>8}{:>12}{:>12}{:>12}  first off",
            "", "results", "off", "mm", "degrees", "relative"
        );
        for (label, spread) in &self.spreads {
            println!(
                "{label:<28}{:>9}{:>8}{:>12.5}{:>12.5}{:>12.1e}  {}",
                spread.lines,
                spread.lines_off,
                spread.distance_m * 1000.0,
                spread.turn_deg,
                spread.relative,
                spread.first_off
            );
        }
        self.spreads.values().all(|spread| spread.lines_off == 0)
    }
}

const HAIR_ROOT: u32 = 24;
const SKIRT_ROOT: u32 = 36;
const LEFT_IK: u32 = 54;
const LEFT_THIGH_COPY: u32 = 56;

fn joint_places() -> Vec<(Option<u32>, Vec3)> {
    let mut places = vec![
        (None, Vec3::new(0.0, 0.95, 0.0)),
        (Some(0), Vec3::new(0.0, 0.12, 0.0)),
        (Some(1), Vec3::new(0.0, 0.15, 0.0)),
        (Some(2), Vec3::new(0.0, 0.12, 0.0)),
        (Some(3), Vec3::new(0.0, 0.12, 0.0)),
        (Some(4), Vec3::new(0.0, 0.1, 0.0)),
        (Some(5), Vec3::new(-0.03, 0.06, -0.07)),
        (Some(5), Vec3::new(0.03, 0.06, -0.07)),
        (Some(0), Vec3::new(-0.1, -0.05, 0.0)),
        (Some(8), Vec3::new(0.0, -0.4, -0.02)),
        (Some(9), Vec3::new(0.0, -0.4, 0.02)),
        (Some(10), Vec3::new(0.0, -0.07, -0.13)),
        (Some(0), Vec3::new(0.1, -0.05, 0.0)),
        (Some(12), Vec3::new(0.0, -0.4, -0.02)),
        (Some(13), Vec3::new(0.0, -0.4, 0.02)),
        (Some(14), Vec3::new(0.0, -0.07, -0.13)),
        (Some(3), Vec3::new(-0.05, 0.08, 0.0)),
        (Some(16), Vec3::new(-0.12, 0.0, 0.0)),
        (Some(17), Vec3::new(-0.26, 0.0, 0.0)),
        (Some(18), Vec3::new(-0.24, 0.0, 0.0)),
        (Some(3), Vec3::new(0.05, 0.08, 0.0)),
        (Some(20), Vec3::new(0.12, 0.0, 0.0)),
        (Some(21), Vec3::new(0.26, 0.0, 0.0)),
        (Some(22), Vec3::new(0.24, 0.0, 0.0)),
    ];
    for x in [-1.0, 0.0, 1.0] {
        places.push((Some(5), Vec3::new(0.07 * x, 0.1, 0.09)));
        for _ in 1..4 {
            places.push((Some(places.len() as u32 - 1), Vec3::new(0.0, -0.09, 0.01)));
        }
    }
    for (x, z) in [
        (0.0, -1.0),
        (0.87, -0.5),
        (0.87, 0.5),
        (0.0, 1.0),
        (-0.87, 0.5),
        (-0.87, -0.5),
    ] {
        places.push((Some(0), Vec3::new(x * 0.13, 0.02, z * 0.13)));
        for _ in 1..3 {
            let offset = Vec3::new(x * 0.04, -0.15, z * 0.04);
            places.push((Some(places.len() as u32 - 1), offset));
        }
    }
    places.extend([
        (None, Vec3::new(-0.1, 0.1, 0.0)),
        (None, Vec3::new(0.1, 0.1, 0.0)),
        (Some(0), Vec3::new(-0.1, -0.05, 0.0)),
        (Some(56), Vec3::new(0.0, -0.4, -0.02)),
    ]);
    places
}

fn joint_name(joint: u32) -> String {
    format!("J{joint}")
}

fn random_skeleton(random: &mut Random) -> Skeleton {
    let mut skeleton = Skeleton::default();
    for (index, (parent, offset)) in joint_places().into_iter().enumerate() {
        let bind_translation = offset + random.vector(0.01);
        skeleton.joints.push(Joint {
            name: joint_name(index as u32),
            parent,
            bind_translation,
            bind_rotation: random.turn(0.1),
            ..Joint::default()
        });
    }
    let model = model_matrices(&skeleton, &bind_pose(&skeleton));
    for (joint, matrix) in std::iter::zip(&mut skeleton.joints, model) {
        joint.inverse_bind_matrix = matrix.inverse();
    }
    skeleton
}

fn random_pose(skeleton: &Skeleton, random: &mut Random, reach: f32) -> Vec<JointTransform> {
    let mut pose = bind_pose(skeleton);
    for joint in &mut pose {
        joint.rotation = (joint.rotation * random.turn(reach)).normalize();
    }
    pose
}

fn model_matrices(skeleton: &Skeleton, pose: &[JointTransform]) -> Vec<Mat4> {
    let mut model = Vec::new();
    compute_model_matrices(skeleton, pose, &mut model);
    model
}

fn compare_two_bone_ik(out: &mut Comparison) {
    for case in 0..500 {
        out.case = format!("case {case}");
        let mut random = Random(case);
        let skeleton = random_skeleton(&mut random);
        let mut local = random_pose(&skeleton, &mut random, 0.4);
        let mut model = model_matrices(&skeleton, &local);
        let root = [8, 12, 17, 21][case as usize % 4];
        let target = model[root as usize + 2].0[3].xyz() + random.vector(0.35);
        let pole = random.vector(1.0);
        let bend = if random.one_in(2) {
            Bend::AsPosed
        } else {
            Bend::Toward(pole)
        };
        let weight = random.one_in_or(3, 0.0, 1.0, 1.0);
        let end = random.next() % 3;
        let end_rotation = random.turn(1.0);
        let end_normal = random.vector(0.5) + Vec3::UP;
        let ik = TwoBoneIk {
            root,
            mid: root + 1,
            end: root + 2,
            target,
            bend,
            end_goal: match end {
                1 => EndGoal::Rotation(end_rotation),
                2 => EndGoal::TiltTo(end_normal.normalize()),
                _ => EndGoal::Follow,
            },
            weight,
        };
        solve_two_bone_ik(&ik, &mut PoseEdit::new(&skeleton, &mut local, &mut model));
        out.matrices("two_bone_ik.model", &model);
    }
}

fn compare_look_at(out: &mut Comparison) {
    for case in 0..300 {
        out.case = format!("case {case}");
        let mut random = Random(1000 + case);
        let skeleton = random_skeleton(&mut random);
        let mut local = random_pose(&skeleton, &mut random, 0.2);
        let mut model = model_matrices(&skeleton, &local);
        let ik = LookAtIk {
            upper_chest: (!random.one_in(4)).then_some(3),
            neck: (!random.one_in(4)).then_some(4),
            head: 5,
            eyes: [
                (!random.one_in(4)).then_some(6),
                (!random.one_in(4)).then_some(7),
            ],
            target: Vec3::new(0.0, 1.5, -1.0) + random.vector(1.5),
            weight: random.within(0.0, 1.0),
            max_yaw_rad: random.within(0.3, 1.4),
            max_pitch_rad: random.within(0.3, 1.0),
            head_t_pose_rotation: {
                let knows = random.one_in(2);
                let rotation = random.turn(0.1);
                knows.then_some(rotation)
            },
        };
        solve_look_at(&ik, &mut PoseEdit::new(&skeleton, &mut local, &mut model));
        out.matrices("look_at.model", &model);
    }
}

fn random_avatar(random: &mut Random) -> Avatar {
    let mut avatar = Avatar::default();
    let bones = [
        BoneId::Hips,
        BoneId::Spine,
        BoneId::Chest,
        BoneId::UpperChest,
        BoneId::Neck,
        BoneId::Head,
        BoneId::LeftEye,
        BoneId::RightEye,
        BoneId::LeftUpperLeg,
        BoneId::LeftLowerLeg,
        BoneId::LeftFoot,
        BoneId::LeftToes,
        BoneId::RightUpperLeg,
        BoneId::RightLowerLeg,
        BoneId::RightFoot,
        BoneId::RightToes,
        BoneId::LeftShoulder,
        BoneId::LeftUpperArm,
        BoneId::LeftLowerArm,
        BoneId::LeftHand,
        BoneId::RightShoulder,
        BoneId::RightUpperArm,
        BoneId::RightLowerArm,
        BoneId::RightHand,
    ];
    for (joint, bone) in bones.into_iter().enumerate() {
        avatar.bones[bone as usize].joint_index = Some(joint as u32);
    }
    let shapes = [
        (BoneId::Hips, Vec3::new(0.0, -0.4, 0.0), 0.2),
        (BoneId::Chest, Vec3::new(0.0, 0.2, 0.0), 0.13),
        (BoneId::LeftUpperLeg, Vec3::new(0.0, -0.4, 0.0), 0.08),
        (BoneId::RightUpperLeg, Vec3::new(0.0, -0.4, 0.0), 0.08),
        (BoneId::LeftLowerArm, Vec3::new(-0.24, 0.0, 0.0), 0.04),
        (BoneId::RightLowerArm, Vec3::new(0.24, 0.0, 0.0), 0.04),
        (BoneId::LeftHand, Vec3::new(-0.1, 0.0, 0.0), 0.04),
        (BoneId::RightHand, Vec3::new(0.1, 0.0, 0.0), 0.04),
    ];
    for (bone, end_m, radius_m) in shapes {
        avatar.body_shapes.push(BodyShape {
            bone,
            start_m: random.vector(0.02),
            end_m,
            start_radius_m: radius_m * random.within(0.8, 1.2),
            end_radius_m: radius_m * random.within(0.8, 1.2),
            flat_ends: random.one_in(3),
        });
    }
    avatar
}

fn compare_arm_clearance(out: &mut Comparison) {
    for case in 0..500 {
        out.case = format!("case {case}");
        let mut random = Random(2000 + case);
        let skeleton = random_skeleton(&mut random);
        let avatar = random_avatar(&mut random);
        let mut local = random_pose(&skeleton, &mut random, 0.1);
        for (upper_arm, low, high) in [(17, 0.4, 1.2), (21, -1.2, -0.4)] {
            let (x, y) = (random.within(-0.6, 0.6), random.within(-0.6, 0.6));
            local[upper_arm].rotation = turn(x, y, random.within(low, high));
        }
        let model_poses: Vec<JointTransform> = model_matrices(&skeleton, &local)
            .iter()
            .map(|matrix| JointTransform {
                translation: matrix.0[3].xyz(),
                rotation: Mat3::from_mat4(matrix).to_quat().normalize(),
                scale: Vec3::splat(1.0),
            })
            .collect();
        let rig = ArmClearanceRig::new(&avatar).expect("the avatar has body shapes");
        rig.keep_arms_out_of_body(&model_poses, &mut Vec::new(), &mut local);
        out.matrices("arm_clearance.model", &model_matrices(&skeleton, &local));
    }
}

fn walking_pose(skeleton: &Skeleton, phase: f32, stride: f32) -> Vec<JointTransform> {
    let mut pose = bind_pose(skeleton);
    let mut pitch = |joint: usize, half_tan: f32| {
        pose[joint].rotation = (turn(half_tan, 0.0, 0.0) * pose[joint].rotation).normalize();
    };
    for (thigh, offset) in [(8, 0.0), (12, 0.5)] {
        let (swing, cos) = ((phase + offset) * TAU).sin_cos();
        let lift = cos.max(0.0);
        pitch(thigh, swing * 0.3 * stride + lift * 0.1 * stride);
        pitch(thigh + 1, -lift * 0.4 * stride - 0.05);
        pitch(thigh + 2, lift * 0.2 * stride);
    }
    pose[0].translation.y -= 0.02 * stride;
    pose
}

struct Walk {
    frame: LocomotionFrame,
    has_clip_contacts: bool,
    velocity_mps: Vec3,
    goal_mps: Vec3,
    yaw: f32,
    yaw_per_tick: f32,
    phase: f32,
    air_sec: f32,
}

impl Walk {
    /// Returns the speed.
    fn advance(&mut self, random: &mut Random) -> f32 {
        let frame = &mut self.frame;
        if random.one_in(30) {
            let speed_mps = if random.one_in(3) {
                0.0
            } else {
                random.within(0.5, 6.0)
            };
            self.goal_mps = Vec3::new(random.within(-0.3, 0.3) * speed_mps, 0.0, -speed_mps);
            self.yaw_per_tick = random.one_in_or(2, -0.05, 0.05, 0.0);
        }
        if random.one_in(60) {
            self.air_sec = 0.4;
        }
        if random.one_in(50) {
            frame.crouching = !frame.crouching;
        }
        if random.one_in(40) {
            frame.pose_jump_count += 1;
            self.phase += 0.4;
        }
        self.yaw += self.yaw_per_tick;
        self.velocity_mps += (self.goal_mps - self.velocity_mps) * 0.15;
        let speed_mps = self.velocity_mps.x.hypot(self.velocity_mps.z);
        frame.entity_rotation = turn(0.0, self.yaw * 0.5, 0.0);
        let step = frame.entity_rotation * (self.velocity_mps * frame.delta_sec);
        frame.grounded = self.air_sec <= 0.0;
        let fall_m = if frame.grounded {
            0.0
        } else {
            (0.2 - self.air_sec) * 12.0 * frame.delta_sec
        };
        self.air_sec -= frame.delta_sec;
        frame.entity_position = frame
            .entity_position
            .translated(Vec3::new(step.x, -fall_m, step.z));
        self.phase += speed_mps * 0.7 * frame.delta_sec;
        frame.foot_floor_m = [0.02 * self.phase.sin(), 0.0];
        frame.uses_clip_contacts = self.has_clip_contacts;
        let cycle = self.phase - self.phase.floor();
        let left_stands = cycle > 0.25 && cycle < 0.75;
        frame.clip_contacts = [left_stands, !left_stands];
        speed_mps
    }
}

fn compare_locomotion(out: &mut Comparison) {
    for case in 0..60 {
        let mut random = Random(3000 + case);
        let skeleton = random_skeleton(&mut random);
        let leg = |thigh: u32| {
            Some(Leg {
                thigh,
                calf: thigh + 1,
                foot: thigh + 2,
                toes: (case % 5 != 0).then_some(thigh + 3),
            })
        };
        let joints = LocomotionJoints {
            hips: Some(0),
            spine: Some(1),
            chest: Some(3),
            neck: Some(4),
            upper_arms: [Some(17), Some(21)],
            legs: [leg(8), leg(12)],
        };
        let entity_scale = Vec3::splat(random.within(0.8, 1.2));
        let mut walk = Walk {
            frame: LocomotionFrame {
                delta_sec: 1.0 / 60.0,
                entity_scale,
                plays_recorded_gait: case % 4 == 3,
                ..LocomotionFrame::default()
            },
            has_clip_contacts: case % 3 == 2,
            velocity_mps: Vec3::ZERO,
            goal_mps: Vec3::ZERO,
            yaw: 0.0,
            yaw_per_tick: 0.0,
            phase: random.within(0.0, 1.0),
            air_sec: 0.0,
        };
        let mut state = LocomotionAdjustmentState::default();
        for tick in 0..150 {
            out.case = format!("case {case} tick {tick}");
            let speed_mps = walk.advance(&mut random);
            let frame = &walk.frame;
            let mut local = walking_pose(&skeleton, walk.phase, (speed_mps / 2.0).min(1.0));
            let motion = state.track_motion(frame);
            let velocity_mps = motion.velocity_mps;
            let lean = LeanSettings::default();
            state.lean(&lean, frame, &motion, &joints, &skeleton, &mut local);
            let mut model = model_matrices(&skeleton, &local);
            out.matrices("locomotion.lean", &model);
            let mut pose = PoseEdit::new(&skeleton, &mut local, &mut model);
            let landing = LandingSettings::default();
            state.absorb_landing(&landing, frame, velocity_mps, &joints, &mut pose);
            out.matrices("locomotion.landing", &model);
            let mut pose = PoseEdit::new(&skeleton, &mut local, &mut model);
            state.crouch(&CrouchSettings::default(), frame, &joints, &mut pose);
            out.matrices("locomotion.crouch", &model);
            let clip_mps = Vec2::new(0.0, -(speed_mps * 0.8).max(0.2));
            let mut pose = PoseEdit::new(&skeleton, &mut local, &mut model);
            let stride = StrideWarpingSettings::default();
            state.warp_stride(&stride, frame, velocity_mps, clip_mps, &joints, &mut pose);
            out.matrices("locomotion.stride", &model);
            let mut pose = PoseEdit::new(&skeleton, &mut local, &mut model);
            state.lock_feet(&FootLockSettings::default(), frame, &joints, &mut pose);
            out.matrices("locomotion.foot_lock", &model);
            out.numbers("locomotion.velocity", &velocity_mps.to_array());
            out.numbers(
                "locomotion.state",
                &[
                    state.lean_rad.x,
                    state.lean_rad.y,
                    state.stride_ratio,
                    state.landing_drop_m,
                    state.crouch,
                    state.pinned_hips_drop_m,
                ],
            );
            for foot in &state.feet {
                let is_settling = matches!(foot.phase, FootPhase::Settling);
                let flags = [foot.is_locked(), is_settling].map(|flag| f32::from(u8::from(flag)));
                out.numbers("locomotion.foot.flags", &flags);
                let offset = foot.release_offset_m;
                out.numbers(
                    "locomotion.foot.offset_m",
                    &[offset.x, offset.y, offset.z, foot.lift_m],
                );
            }
        }
    }
}

fn collider(joint: u32, offset: Vec3, tail: Vec3, radius: f32, is_capsule: bool) -> Collider {
    Collider {
        joint_name: joint_name(joint),
        joint_index: Some(joint),
        is_capsule,
        offset,
        tail,
        radius,
    }
}

fn random_spring(
    random: &mut Random,
    first_joint: u32,
    count: u32,
    group: u32,
    chain_with_sides: Option<u32>,
) -> Spring {
    let has_center = random.one_in(4);
    let end_tail_local_offset = if random.one_in(2) {
        Vec3::new(0.0, -0.07, 0.0)
    } else {
        Vec3::ZERO
    };
    let swing = Swing {
        hit_radius: random.within(0.0, 0.03),
        stiffness: random.within(0.2, 3.0),
        gravity_power: random.within(0.0, 1.0),
        drag_force: random.within(0.1, 0.8),
        max_angle_rad: random.one_in_or(2, 0.3, 1.2, 0.0),
        pull_toward_pose: random.one_in_or(3, 0.0, 0.5, 0.0),
        ..Swing::default()
    };
    let joints = (0..count).map(|joint| SpringJoint {
        joint_name: joint_name(first_joint + joint),
        joint_index: Some(first_joint + joint),
        swing: Swing {
            turns_with_parent: joint > 0 && random.one_in(8),
            ..swing.clone()
        },
        side_joint_names: chain_with_sides.map_or_else(Vec::new, |chain| {
            [1, 5]
                .map(|side| joint_name(SKIRT_ROOT + (chain + side) % 6 * 3 + joint))
                .to_vec()
        }),
    });
    Spring {
        name: format!("S{first_joint}"),
        joints: joints.collect(),
        collider_group_indices: vec![group],
        center_joint_name: if has_center {
            joint_name(0)
        } else {
            String::new()
        },
        center_joint_index: has_center.then_some(0),
        end_tail_local_offset,
    }
}

fn random_spring_bones(random: &mut Random) -> SpringBoneSet {
    let head = Vec3::new(0.0, 0.08, 0.0);
    let thigh_end = Vec3::new(0.0, -0.38, 0.0);
    let hair = Vec3::new(0.0, -0.04, 0.0);
    let mut set = SpringBoneSet {
        colliders: vec![
            collider(5, head, head, 0.09, false),
            collider(3, Vec3::ZERO, Vec3::new(0.0, 0.1, 0.0), 0.1, true),
            collider(8, Vec3::ZERO, thigh_end, 0.07, true),
            collider(12, Vec3::ZERO, thigh_end, 0.07, true),
            collider(HAIR_ROOT + 5, hair, hair, 0.02, false),
        ],
        collider_groups: [("head", vec![0, 1]), ("legs", vec![2, 3, 4])]
            .map(|(name, collider_indices)| ColliderGroup {
                name: name.to_owned(),
                collider_indices,
            })
            .to_vec(),
        springs: Vec::new(),
    };
    for chain in 0..3 {
        set.springs
            .push(random_spring(random, HAIR_ROOT + chain * 4, 4, 0, None));
    }
    let has_sides = random.one_in(2);
    for chain in 0..6 {
        let sides = has_sides.then_some(chain);
        set.springs
            .push(random_spring(random, SKIRT_ROOT + chain * 3, 3, 1, sides));
    }
    set
}

fn compare_spring_bone_rig(rig: &SpringBoneRig, out: &mut Comparison) {
    let per_joint = |count: fn(&plana_anim::spring_bone_rig::SimJoint) -> usize| -> usize {
        rig.sim_joints.iter().map(count).sum()
    };
    let counts = [
        rig.chain_count as usize,
        rig.joints_over_budget as usize,
        rig.sim_joints.len(),
        rig.nodes.len(),
        rig.anchor_joints.len(),
        per_joint(|joint| joint.near_bodies.len()),
        per_joint(|joint| joint.driven_colliders.len()),
        per_joint(|joint| joint.collider_refs.len()),
    ];
    out.numbers("spring_bone.rig", &counts.map(|count| count as f32));
    let allowances: Vec<f32> = rig
        .sim_joints
        .iter()
        .flat_map(|joint| &joint.collider_refs)
        .map(|collider| collider.allowance)
        .collect();
    out.numbers("spring_bone.allowances", &allowances);
}

fn compare_spring_bones(out: &mut Comparison) {
    const TICK_SEC: f32 = 1.0 / 60.0;
    for case in 0..80 {
        out.case = format!("case {case}");
        let mut random = Random(4000 + case);
        let skeleton = random_skeleton(&mut random);
        let set = random_spring_bones(&mut random);
        let max_joints = if case % 10 == 0 { 20 } else { 1024 };
        let rig = SpringBoneRig::new(&skeleton, &set, max_joints);
        compare_spring_bone_rig(&rig, out);

        let mut tuning = SpringBoneTuning {
            substeps: 1 + (random.next() % 3) as u32,
            ..SpringBoneTuning::default()
        };
        tuning.wind.strength = random.one_in_or(2, 0.0, 2.0, 0.0);
        tuning.wind.gust_strength = random.within(0.0, 1.0);
        let mut step = SpringBoneStep {
            tick_sec: TICK_SEC,
            entity_scale: random.within(0.8, 1.3),
            anchor_inertia_scale: random.within(0.0, 1.0),
            ..SpringBoneStep::default()
        };
        let speed_mps = random.within(0.0, 5.0);
        let yaw_per_tick = random.within(-0.08, 0.08);
        let (mut yaw, mut phase) = (0.0, 0.0);
        let mut sim = SpringBoneSim::default();
        for tick in 0..90 {
            out.case = format!("case {case} tick {tick}");
            step.delta_sec = if random.one_in(20) {
                TICK_SEC * 3.0
            } else {
                TICK_SEC
            };
            step.sim_time_sec = f64::from(tick) / 60.0;
            if tick / 30 != 1 {
                yaw += yaw_per_tick;
                phase += 0.03;
            }
            step.entity_rotation = turn(0.0, yaw * 0.5, 0.0);
            if tick / 30 != 1 {
                let moved = step.entity_rotation * Vec3::new(0.0, 0.0, -speed_mps * TICK_SEC);
                step.entity_position = step
                    .entity_position
                    .translated(Vec3::new(moved.x, 0.0, moved.z));
            }
            let local_poses = walking_pose(&skeleton, phase, 1.0);
            let mut model = model_matrices(&skeleton, &local_poses);
            let mut skinning = Vec::new();
            compute_skinning_matrices(&skeleton, &model, &mut skinning);
            let mut pose = SwungPose {
                skeleton: &skeleton,
                local_poses: &local_poses,
                model_matrices: &mut model,
                skinning_matrices: &mut skinning,
            };
            sim.step(&rig, &tuning, &step, &mut pose);
            out.matrices("spring_bone.model", &model);
            out.matrices("spring_bone.skinning", &skinning);
            let counts = [
                sim.last_substeps,
                sim.reset_count,
                sim.last_penetrations,
                sim.last_angle_clamps,
            ];
            out.numbers("spring_bone.counts", &counts.map(|count| count as f32));
        }
    }
}

fn random_leg_chain(random: &mut Random, ik_joint: u32, thigh: u32) -> IkChain {
    let loop_count = 5 + (random.next() % 40) as u32;
    let limit_angle = random.within(0.2, 2.5);
    let limits = match random.next() % 3 {
        1 => Some((
            Vec3::new(-PI, 0.0, 0.0),
            Vec3::new(-0.008_726_646, 0.0, 0.0),
        )),
        2 => Some((Vec3::new(-2.0, -0.2, -0.3), Vec3::new(0.1, 0.2, 0.3))),
        _ => None,
    };
    let knee = IkLink {
        joint: thigh + 1,
        limits,
    };
    let hip = IkLink {
        joint: thigh,
        limits: None,
    };
    IkChain {
        ik_joint,
        effector_joint: thigh + 2,
        loop_count,
        limit_angle,
        links: vec![knee, hip],
    }
}

fn compare_mmd_rig(out: &mut Comparison) {
    let mut scratch = MmdSolveScratch::default();
    for case in 0..500 {
        out.case = format!("case {case}");
        let mut random = Random(5000 + case);
        let mut skeleton = random_skeleton(&mut random);
        let rig = &mut skeleton.mmd_rig;
        rig.evaluation_order = (0..skeleton.joints.len() as u32).collect();
        rig.ik_chains = [(LEFT_IK, 8), (LEFT_IK + 1, 12)]
            .map(|(ik_joint, thigh)| random_leg_chain(&mut random, ik_joint, thigh))
            .to_vec();
        let ratio = random.within(-1.0, 1.5);
        let translation = random.one_in(2);
        let local = random.one_in(3);
        let turned = |joint, source, ratio| Append {
            joint,
            source,
            ratio,
            rotation: true,
            translation: false,
            local: false,
        };
        rig.appends = vec![
            Append {
                translation,
                local,
                ..turned(LEFT_THIGH_COPY, 8, ratio)
            },
            turned(LEFT_THIGH_COPY + 1, 9, 1.0),
            turned(7, 6, ratio),
        ];

        let mut pose = random_pose(&skeleton, &mut random, 0.1);
        pose[8].translation += random.vector(0.03);
        for ik_joint in [LEFT_IK, LEFT_IK + 1] {
            pose[ik_joint as usize].translation += Vec3::new(0.0, 0.15, 0.0) + random.vector(0.2);
        }
        let ik_enabled = [true, !random.one_in(5)];
        let skipped: &[u32] = if random.one_in(4) { &[2] } else { &[] };
        let stats = solve_mmd_rig(&skeleton, &ik_enabled, skipped, &mut pose, &mut scratch);
        out.matrices("mmd.model", &model_matrices(&skeleton, &pose));
        let counts = [
            stats.ik_chains_solved,
            stats.ik_chains_disabled,
            stats.appends_applied,
        ];
        out.numbers("mmd.counts", &counts.map(|count| count as f32));
        out.numbers("mmd.error_m", &[stats.max_ik_error_m]);
    }
}

fn main() -> ExitCode {
    let path = std::env::args()
        .nth(1)
        .expect("the file with the output of the C++ program");
    let file = File::open(&path).expect("the file with the output of the C++ program");
    let mut out = Comparison {
        lines: BufReader::new(file).lines(),
        case: String::new(),
        spreads: BTreeMap::new(),
    };
    compare_two_bone_ik(&mut out);
    compare_look_at(&mut out);
    compare_arm_clearance(&mut out);
    compare_locomotion(&mut out);
    compare_spring_bones(&mut out);
    compare_mmd_rig(&mut out);
    if out.report() {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
