//! Lets the difference to an old pose fade away on top of a new one, instead of blending two poses.

use std::f32::consts::LN_2;
use std::ops::{Add, Mul, Sub};

use plana_core::math::{Quat, Vec3};

use crate::pose::JointTransform;

const SETTLED_ROTATION_RAD: f32 = 1e-3;
const SETTLED_TRANSLATION_M: f32 = 1e-4;
const SETTLED_ROTATION_RAD_PER_SEC: f32 = 1e-2;
const SETTLED_TRANSLATION_MPS: f32 = 1e-3;

pub fn half_life_to_damping(half_life_sec: f32) -> f32 {
    4.0 * LN_2 / (half_life_sec.max(0.0) + 1e-5)
}

/// The share of an old value that is left after some time.
pub fn share_left(delta_sec: f32, half_life_sec: f32) -> f32 {
    (-delta_sec / half_life_sec).exp2()
}

pub trait Springy:
    Copy + Add<Output = Self> + Sub<Output = Self> + Mul<f32, Output = Self>
{
}
impl<T: Copy + Add<Output = T> + Sub<Output = T> + Mul<f32, Output = T>> Springy for T {}

/// Critically damped, toward zero.
pub fn decay_spring<T: Springy>(
    offset: &mut T,
    velocity: &mut T,
    half_life_sec: f32,
    delta_sec: f32,
) {
    if delta_sec > 0.0 {
        let half_damping = half_life_to_damping(half_life_sec) * 0.5;
        let pull = *velocity + *offset * half_damping;
        let decay = (-half_damping * delta_sec).exp();
        *offset = (*offset + pull * delta_sec) * decay;
        *velocity = (*velocity - pull * half_damping * delta_sec) * decay;
    }
}

/// Critically damped, toward `goal`.
pub fn damp_spring<T: Springy>(
    value: &mut T,
    velocity: &mut T,
    goal: T,
    half_life_sec: f32,
    delta_sec: f32,
) {
    let mut offset = *value - goal;
    decay_spring(&mut offset, velocity, half_life_sec, delta_sec);
    *value = goal + offset;
}

/// The short way around, as an axis whose length is the angle.
pub fn to_scaled_axis(rotation: Quat) -> Vec3 {
    let short = if rotation.w < 0.0 {
        -rotation
    } else {
        rotation
    };
    let imaginary = Vec3::new(short.x, short.y, short.z);
    let sin_half = imaginary.length();
    if sin_half < 1e-8 {
        imaginary * 2.0
    } else {
        imaginary * (2.0 * sin_half.atan2(short.w) / sin_half)
    }
}

pub fn from_scaled_axis(scaled_axis: Vec3) -> Quat {
    let angle = scaled_axis.length();
    if angle < 1e-8 {
        let half = scaled_axis * 0.5;
        Quat::from_xyzw(half.x, half.y, half.z, 1.0).normalize()
    } else {
        Quat::from_axis_angle(scaled_axis / angle, angle)
    }
}

#[derive(Clone, Copy, Debug, Default)]
struct JointOffset {
    rotation: Vec3,
    rotation_velocity: Vec3,
    translation: Vec3,
    translation_velocity: Vec3,
}

/// What of an old pose is still shown on top of the pose that plays.
#[derive(Clone, Debug, Default)]
pub struct Inertialization {
    pub active: bool,
    joints: Vec<JointOffset>,
}

/// The poses on both sides of a change. A previous pose of another length is taken as unknown.
#[derive(Clone, Copy, Debug, Default)]
pub struct PoseChange<'a> {
    pub shown: &'a [JointTransform],
    pub previously_shown: &'a [JointTransform],
    pub destination: &'a [JointTransform],
    pub previous_destination: &'a [JointTransform],
    pub delta_sec: f32,
    /// `previously_shown` leaves out how the difference to an older pose faded meanwhile.
    pub adds_last_fade: bool,
}

impl Inertialization {
    pub fn begin(&mut self, change: PoseChange) {
        let joint_count = change.destination.len();
        if change.shown.len() != joint_count || joint_count == 0 {
            self.active = false;
            return;
        }
        let has_velocity = change.previously_shown.len() == joint_count && change.delta_sec > 1e-5;
        let destination_moves = has_velocity && change.previous_destination.len() == joint_count;
        let base = if destination_moves {
            change.previous_destination
        } else {
            change.destination
        };
        let fades = change.adds_last_fade && self.active && self.joints.len() == joint_count;
        self.joints.resize(joint_count, JointOffset::default());
        for (joint, last) in self.joints.iter_mut().enumerate() {
            let (shown, base) = (change.shown[joint], base[joint]);
            let mut offset = JointOffset {
                rotation: to_scaled_axis(shown.rotation * base.rotation.inverse()),
                translation: shown.translation - base.translation,
                ..JointOffset::default()
            };
            if has_velocity {
                let per_sec = 1.0 / change.delta_sec;
                let (turned, moved) = step_between(change.previously_shown[joint], shown);
                offset.rotation_velocity = turned * per_sec;
                offset.translation_velocity = moved * per_sec;
                if destination_moves {
                    let (turned, moved) = step_between(base, change.destination[joint]);
                    offset.rotation_velocity -= turned * per_sec;
                    offset.translation_velocity -= moved * per_sec;
                }
            }
            if fades {
                offset.rotation_velocity += last.rotation_velocity;
                offset.translation_velocity += last.translation_velocity;
            }
            *last = offset;
        }
        self.active = true;
    }

    /// `joint_half_life_sec` holds one for each joint, or nothing: then all take `half_life_sec`.
    pub fn step(&mut self, joint_half_life_sec: &[f32], half_life_sec: f32, delta_sec: f32) {
        if !self.active || delta_sec.is_nan() || delta_sec <= 0.0 {
            return;
        }
        let per_joint = joint_half_life_sec.len() == self.joints.len();
        let mut settled = true;
        for (index, joint) in self.joints.iter_mut().enumerate() {
            let half_life = if per_joint {
                joint_half_life_sec[index]
            } else {
                half_life_sec
            };
            decay_spring(
                &mut joint.rotation,
                &mut joint.rotation_velocity,
                half_life,
                delta_sec,
            );
            decay_spring(
                &mut joint.translation,
                &mut joint.translation_velocity,
                half_life,
                delta_sec,
            );
            settled &= joint.rotation.length() < SETTLED_ROTATION_RAD
                && joint.rotation_velocity.length() < SETTLED_ROTATION_RAD_PER_SEC
                && joint.translation.length() < SETTLED_TRANSLATION_M
                && joint.translation_velocity.length() < SETTLED_TRANSLATION_MPS;
        }
        self.active = !settled;
    }

    pub fn apply(&self, pose: &mut [JointTransform]) {
        if !self.active || self.joints.len() != pose.len() {
            return;
        }
        for (shown, offset) in pose.iter_mut().zip(&self.joints) {
            shown.rotation = (from_scaled_axis(offset.rotation) * shown.rotation).normalize();
            shown.translation += offset.translation;
        }
    }
}

fn step_between(from: JointTransform, to: JointTransform) -> (Vec3, Vec3) {
    (
        to_scaled_axis(to.rotation * from.rotation.inverse()),
        to.translation - from.translation,
    )
}
