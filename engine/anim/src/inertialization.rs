//! Lets the difference to an old pose fade away on top of a new one, instead of blending two poses.

use std::f32::consts::{LN_2, TAU};
use std::mem::take;
use std::ops::{Add, Mul, Sub};

use plana_core::math::{Quat, Vec3};

use crate::pose::JointTransform;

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

/// What is left of an offset some time after it began to fade: the shares of the offset and of its velocity back then.
/// Speed and acceleration have no step at the start or the end. A spring jerks a limb as it takes hold.
pub fn fade_shares(elapsed_sec: f32, half_life_sec: f32) -> [f32; 2] {
    const OFFSET_HALF_LIVES: f32 = 3.5;
    /// A limb that keeps its old speed for longer swings far past any pose of the clips.
    const VELOCITY_HALF_LIVES: f32 = 1.4;
    if half_life_sec <= 0.0 {
        return [0.0; 2];
    }
    let progress = |half_lives: f32| (elapsed_sec / (half_life_sec * half_lives)).min(1.0);
    let (u, v) = (progress(OFFSET_HALF_LIVES), progress(VELOCITY_HALF_LIVES));
    [
        1.0 - u * u * u * (10.0 - u * (15.0 - u * 6.0)),
        (v - v * v * v * (6.0 - v * (8.0 - v * 3.0))) * half_life_sec * VELOCITY_HALF_LIVES,
    ]
}

/// How one joint leaves the old motion for the new one.
#[derive(Clone, Copy, Debug, Default)]
struct JointFade {
    /// Goes on the way it moved, until the speed of the new motion is known.
    leaving: JointTransform,
    leaving_spin: Vec3,
    leaving_velocity: Vec3,
    rotation: Vec3,
    rotation_velocity: Vec3,
    translation: Vec3,
    translation_velocity: Vec3,
    half_life_sec: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
enum FadeStage {
    #[default]
    Begun,
    KnowsNewPose,
    KnowsNewSpeed,
}

/// What of an old motion is still shown on top of the one that plays.
#[derive(Clone, Debug, Default)]
pub struct Inertialization {
    pub active: bool,
    joints: Vec<JointFade>,
    stage: FadeStage,
    elapsed_sec: f32,
}

/// The last two poses that were shown and the time between them. A previous pose of another length is taken as unknown.
#[derive(Clone, Copy, Debug, Default)]
pub struct ShownMotion<'a> {
    pub pose: &'a [JointTransform],
    pub previous_pose: &'a [JointTransform],
    pub delta_sec: f32,
}

impl Inertialization {
    /// `joint_half_life_sec` holds one for each joint, or nothing: then all take `half_life_sec`.
    pub fn begin(&mut self, shown: ShownMotion, joint_half_life_sec: &[f32], half_life_sec: f32) {
        let moved = shown.previous_pose.len() == shown.pose.len() && shown.delta_sec > 1e-5;
        *self = Self {
            active: !shown.pose.is_empty(),
            joints: take(&mut self.joints),
            ..Self::default()
        };
        self.joints.clear();
        self.joints
            .extend(shown.pose.iter().enumerate().map(|(joint, &leaving)| {
                let (spin, velocity) = if moved {
                    offset_between(shown.previous_pose[joint], leaving)
                } else {
                    (Vec3::ZERO, Vec3::ZERO)
                };
                JointFade {
                    leaving,
                    leaving_spin: spin / shown.delta_sec.max(1e-5),
                    leaving_velocity: velocity / shown.delta_sec.max(1e-5),
                    half_life_sec: *joint_half_life_sec.get(joint).unwrap_or(&half_life_sec),
                    ..JointFade::default()
                }
            }));
    }

    /// Lays what is left of the old motion over the pose of the new one, `delta_sec` after the last one.
    pub fn apply(&mut self, pose: &mut [JointTransform], delta_sec: f32) {
        if !self.active || self.joints.len() != pose.len() {
            self.active = false;
            return;
        }
        if self.stage == FadeStage::KnowsNewSpeed {
            self.elapsed_sec += delta_sec;
        } else {
            for (joint, destination) in self.joints.iter_mut().zip(&*pose) {
                joint.leave_for(*destination, self.stage, delta_sec);
            }
            if delta_sec > 0.0 && self.stage == FadeStage::KnowsNewPose {
                self.elapsed_sec = delta_sec;
                self.stage = FadeStage::KnowsNewSpeed;
            } else if delta_sec > 0.0 {
                self.stage = FadeStage::KnowsNewPose;
            }
        }
        self.active = false;
        for (shown, joint) in pose.iter_mut().zip(&self.joints) {
            let [start, velocity] = fade_shares(self.elapsed_sec, joint.half_life_sec);
            self.active |= start > 0.0;
            let rotation = joint.rotation * start + joint.rotation_velocity * velocity;
            shown.rotation = (from_scaled_axis(rotation) * shown.rotation).normalize();
            shown.translation += joint.translation * start + joint.translation_velocity * velocity;
        }
    }
}

impl JointFade {
    fn leave_for(&mut self, destination: JointTransform, stage: FadeStage, delta_sec: f32) {
        let spin = from_scaled_axis(self.leaving_spin * delta_sec);
        self.leaving.rotation = (spin * self.leaving.rotation).normalize();
        self.leaving.translation += self.leaving_velocity * delta_sec;
        let (rotation, translation) = offset_between(destination, self.leaving);
        if stage == FadeStage::Begun {
            (self.rotation, self.translation) = (rotation, translation);
        } else if delta_sec > 0.0 {
            let rotation = same_way_round(rotation, self.rotation);
            self.rotation_velocity = (rotation - self.rotation) / delta_sec;
            self.translation_velocity = (translation - self.translation) / delta_sec;
        }
    }
}

fn offset_between(from: JointTransform, to: JointTransform) -> (Vec3, Vec3) {
    (
        to_scaled_axis(to.rotation * from.rotation.inverse()),
        to.translation - from.translation,
    )
}

/// The short way around flips at half a turn: the other way around, where that is nearer to `other`.
fn same_way_round(scaled_axis: Vec3, other: Vec3) -> Vec3 {
    let angle = scaled_axis.length();
    if angle < 1e-4 || scaled_axis.dot(other) >= 0.0 {
        return scaled_axis;
    }
    let around = scaled_axis * (1.0 - TAU / angle);
    if around.distance(other) < scaled_axis.distance(other) {
        around
    } else {
        scaled_axis
    }
}
