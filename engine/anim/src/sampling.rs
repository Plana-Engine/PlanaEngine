//! The pose and the morph weights of a clip at a time.

use plana_asset::animation::AnimationClip;
use plana_asset::format::TargetProperty;
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec3, mix, slerp_shortest};

use crate::clip_channels::{ChannelKeys, CurveKeys, clip_time_sec, target_name};
use crate::pose::JointTransform;
use crate::runtime::MorphWeight;

/// Writes over `pose`, whose memory is used again.
pub fn write_bind_pose(skeleton: &Skeleton, pose: &mut Vec<JointTransform>) {
    pose.clear();
    pose.extend(skeleton.joints.iter().map(|joint| JointTransform {
        translation: joint.bind_translation,
        rotation: joint.bind_rotation,
        scale: joint.bind_scale,
    }));
}

/// The pose of a clip that was made for this very skeleton. A joint without a channel keeps its bind pose.
pub fn sample_clip(
    skeleton: &Skeleton,
    clip: &AnimationClip,
    time_sec: f32,
    looping: bool,
    pose: &mut Vec<JointTransform>,
) {
    write_bind_pose(skeleton, pose);
    let time_sec = clip_time_sec(clip, time_sec, looping);
    for channel in &clip.channels {
        let values_per_key = match channel.target_property {
            TargetProperty::Translation | TargetProperty::Scale => 3,
            TargetProperty::Rotation => 4,
            _ => continue,
        };
        let Some(joint) = pose.get_mut(channel.target_joint_index as usize) else {
            continue;
        };
        let Some(keys) =
            ChannelKeys::new(clip, channel).filter(|keys| keys.values_per_key == values_per_key)
        else {
            continue;
        };
        match channel.target_property {
            TargetProperty::Translation => {
                let around = CurveKeys::find(keys.times, time_sec, keys.interpolation);
                let [x, y, z] = around.point(&keys);
                joint.translation = Vec3::new(x, y, z);
            }
            TargetProperty::Rotation => {
                let around = CurveKeys::find(keys.times, time_sec, keys.interpolation);
                joint.rotation = around.rotation(&keys);
            }
            _ => {
                let mut scale = keys.sample(time_sec);
                let mut next = || scale.next().unwrap_or(1.0);
                joint.scale = Vec3::new(next(), next(), next());
            }
        }
    }
}

const MIN_MORPH_WEIGHT: f32 = 1e-4;

pub fn sample_morph_weights(
    clip: &AnimationClip,
    time_sec: f32,
    looping: bool,
    morphs: &mut Vec<MorphWeight>,
) {
    morphs.clear();
    let time_sec = clip_time_sec(clip, time_sec, looping);
    for channel in &clip.channels {
        if channel.target_property != TargetProperty::MorphWeights {
            continue;
        }
        let Some(keys) = ChannelKeys::new(clip, channel) else {
            continue;
        };
        let mesh_path = target_name(clip, channel).unwrap_or_default();
        for (index, weight) in (0..).zip(keys.sample(time_sec)) {
            if weight.abs() > MIN_MORPH_WEIGHT {
                morphs.push(MorphWeight {
                    mesh_path: mesh_path.to_owned(),
                    name: String::new(),
                    index: Some(index),
                    weight,
                });
            }
        }
    }
}

/// Adds the weight to the entry of the same mesh and target, or a new entry.
pub fn accumulate_morph_weight(
    morphs: &mut Vec<MorphWeight>,
    mesh_path: &str,
    name: &str,
    index: Option<u32>,
    weight: f32,
) {
    if weight.abs() <= MIN_MORPH_WEIGHT {
        return;
    }
    let known = morphs.iter_mut().find(|known| {
        let is_same_target =
            (index.is_some() && known.index == index) || (!name.is_empty() && known.name == name);
        known.mesh_path == mesh_path && is_same_target
    });
    match known {
        Some(known) => known.weight = (known.weight + weight).clamp(0.0, 1.5),
        None => morphs.push(MorphWeight {
            mesh_path: mesh_path.to_owned(),
            name: name.to_owned(),
            index,
            weight: weight.clamp(0.0, 1.5),
        }),
    }
}

/// Moves `pose` toward `other`, which has the same joints.
pub fn blend_pose_toward(pose: &mut [JointTransform], other: &[JointTransform], alpha: f32) {
    let alpha = alpha.clamp(0.0, 1.0);
    for (joint, other) in pose.iter_mut().zip(other) {
        joint.translation = mix(joint.translation, other.translation, alpha);
        joint.rotation = slerp_shortest(joint.rotation, other.rotation, alpha);
        joint.scale = mix(joint.scale, other.scale, alpha);
    }
}

/// The hips, or the root joint of a skeleton without them.
fn hips_or_root(skeleton: &Skeleton, hips: Option<u32>) -> u32 {
    hips.unwrap_or(skeleton.root_joint_index)
}

/// Every joint above this one, nearest first.
fn parents_of(skeleton: &Skeleton, joint: u32) -> impl Iterator<Item = usize> {
    let parent = |joint: u32| skeleton.joints[joint as usize].parent;
    std::iter::successors(parent(joint), move |&joint| parent(joint)).map(|joint| joint as usize)
}

/// In model space.
pub fn hips_position(skeleton: &Skeleton, hips: Option<u32>, pose: &[JointTransform]) -> Vec3 {
    let hips = hips_or_root(skeleton, hips);
    parents_of(skeleton, hips).fold(pose[hips as usize].translation, |position, parent| {
        let parent = &pose[parent];
        parent.translation + parent.rotation * (parent.scale * position)
    })
}

/// Which way the hips face in model space, around up.
pub fn hips_yaw_rad(
    skeleton: &Skeleton,
    hips: Option<u32>,
    t_pose_rotation: Quat,
    pose: &[JointTransform],
) -> f32 {
    let hips = hips_or_root(skeleton, hips);
    let (parent_rotation, _) = parent_space(skeleton, hips, pose);
    let rotation = (parent_rotation * pose[hips as usize].rotation).normalize();
    let from_t_pose = (rotation * t_pose_rotation.inverse()).normalize();
    let right = from_t_pose * Vec3::RIGHT;
    if right.x * right.x + right.z * right.z <= 1e-6 {
        0.0
    } else {
        (-right.z).atan2(right.x)
    }
}

/// The model rotation and scale of a joint's parent.
fn parent_space(skeleton: &Skeleton, joint: u32, pose: &[JointTransform]) -> (Quat, Vec3) {
    parents_of(skeleton, joint).fold(
        (Quat::IDENTITY, Vec3::splat(1.0)),
        |(rotation, scale), parent| {
            let parent = &pose[parent];
            (
                (parent.rotation * rotation).normalize(),
                parent.scale * scale,
            )
        },
    )
}

/// What a move in model space is for the translation of a joint.
pub fn to_joint_delta(
    skeleton: &Skeleton,
    joint: u32,
    pose: &[JointTransform],
    model_delta: Vec3,
) -> Vec3 {
    let (rotation, scale) = parent_space(skeleton, joint, pose);
    (rotation.inverse() * model_delta) * inverse_scale(scale)
}

/// 1 on an axis without a scale.
pub(crate) fn inverse_scale(scale: Vec3) -> Vec3 {
    let inverse = |scale: f32| {
        if scale.abs() > 1e-5 { 1.0 / scale } else { 1.0 }
    };
    Vec3::new(inverse(scale.x), inverse(scale.y), inverse(scale.z))
}

/// Thigh to knee to ankle.
pub(crate) fn leg_length_m(bind_positions: [Vec3; 3]) -> f32 {
    let [thigh, knee, ankle] = bind_positions;
    (thigh - knee).length() + (knee - ankle).length()
}
