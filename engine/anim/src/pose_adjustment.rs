//! What corrects the pose of the clips: root motion, the upper body layer, the ground under the feet, and where the
//! character looks and reaches.

use std::sync::Arc;

use plana_asset::skeleton::Skeleton;
use plana_core::math::{
    FloatExt, Quat, Vec2, Vec3, WorldPosition, wrap_signed_rad, yaw_forward_xz,
};
use plana_core::string_id::StringId;

use crate::clip_channels::precise_loop_time_sec;
use crate::clips::ClipRef;
use crate::components::{
    AnimationNotifyMessage, FootPlacementRuntime, HandIk, LocomotionInputRuntime, Posture,
};
use crate::evaluation::{RootMotionSpan, WorkItem};
use crate::foot_placement::{FootPlacementSettings, rise_along_slope_m};
use crate::graph::upper_body_mask;
use crate::humanoid_joints::{ArmJoints, HumanoidJoints};
use crate::inertialization::{damp_spring, decay_spring, share_left};
use crate::locomotion_adjustment::{
    CrouchSettings, FootGround, FootLockSettings, FootOnGround, LandingSettings, LeanSettings, Leg,
    LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints, StrideWarpingSettings,
    ankle_to_ball,
};
use crate::motion::MotionRoot;
use crate::pose::{
    JointTransform, PoseEdit, compute_model_matrices, safe_inverse_scale, turn_joint,
};
use crate::runtime::{LocomotionPoseOutput, RootStep, RootYawBase};
use crate::sampling::{hips_position, hips_yaw_rad, to_joint_delta};
use crate::scratch::WorkerScratch;
use crate::two_bone_ik::{
    Bend, EndGoal, LookAtIk, TwoBoneIk, solve_look_at, solve_two_bone_ik, tilt_toward,
};

#[derive(Clone, Copy, Debug)]
struct HipsPose {
    position_m: Vec3,
    yaw_rad: f32,
}

impl HipsPose {
    fn of(item: &WorkItem, pose: &[JointTransform]) -> Self {
        let joints = &item.bound.joints;
        Self {
            position_m: hips_position(item.skeleton(), joints.hips, pose),
            yaw_rad: hips_yaw_rad(
                item.skeleton(),
                joints.hips,
                joints.hips_t_pose_rotation.unwrap_or(Quat::IDENTITY),
                pose,
            ),
        }
    }

    fn sampled(
        item: &WorkItem,
        clip: &ClipRef,
        time_sec: f32,
        scratch: &mut WorkerScratch,
    ) -> Self {
        let WorkerScratch {
            pose_a, sampling, ..
        } = scratch;
        clip.sample(item.skeleton(), time_sec, false, pose_a, sampling);
        Self::of(item, pose_a)
    }

    /// The way to `to`, seen as the clip faces at its start.
    fn delta_to(self, to: Self, clip_start_yaw_rad: f32) -> RootDelta {
        let turned_rad = wrap_signed_rad(self.yaw_rad - clip_start_yaw_rad);
        RootDelta {
            translation_m: Quat::from_axis_angle(Vec3::Y, -turned_rad)
                * (to.position_m - self.position_m),
            yaw_rad: wrap_signed_rad(to.yaw_rad - self.yaw_rad),
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
struct RootDelta {
    translation_m: Vec3,
    yaw_rad: f32,
}

/// Which way the hips face at the start of a clip, kept while the same clip plays.
fn clip_start_yaw_rad(item: &mut WorkItem, clip: &ClipRef, scratch: &mut WorkerScratch) -> f32 {
    let Some(animation) = clip.clip() else {
        return 0.0;
    };
    let rig = clip.retarget_rig();
    let is_same = |base: &&RootYawBase| {
        base.clip.as_ptr() == Arc::as_ptr(animation)
            && base.retarget_rig.as_ref().map(std::sync::Weak::as_ptr) == rig.map(Arc::as_ptr)
    };
    if let Some(known) = item.cache.root_yaw_base.as_ref().filter(is_same) {
        return known.yaw_rad;
    }
    let yaw_rad = HipsPose::sampled(item, clip, 0.0, scratch).yaw_rad;
    item.cache.root_yaw_base = Some(RootYawBase {
        clip: Arc::downgrade(animation),
        retarget_rig: rig.map(Arc::downgrade),
        yaw_rad,
    });
    yaw_rad
}

fn measure_root_delta(
    item: &WorkItem,
    span: &RootMotionSpan,
    start_yaw_rad: f32,
    scratch: &mut WorkerScratch,
) -> RootDelta {
    let duration_sec = span.clip.duration_sec();
    let mut hips_at = |time_sec: f32| HipsPose::sampled(item, &span.clip, time_sec, scratch);
    if !span.looping {
        let from_sec = span.previous_time_sec.clamp(0.0, duration_sec);
        let to_sec = span.time_sec.clamp(0.0, duration_sec);
        return if to_sec > from_sec {
            hips_at(from_sec).delta_to(hips_at(to_sec), start_yaw_rad)
        } else {
            RootDelta::default()
        };
    }
    let from_sec = span.previous_time_sec.rem_euclid(duration_sec);
    let to_sec = span.time_sec.rem_euclid(duration_sec);
    let before = hips_at(from_sec);
    let now = hips_at(to_sec);
    if to_sec >= from_sec {
        return before.delta_to(now, start_yaw_rad);
    }
    let to_end = before.delta_to(hips_at(duration_sec), start_yaw_rad);
    let from_start = hips_at(0.0).delta_to(now, start_yaw_rad);
    RootDelta {
        translation_m: to_end.translation_m
            + Quat::from_axis_angle(Vec3::Y, to_end.yaw_rad) * from_start.translation_m,
        yaw_rad: to_end.yaw_rad + from_start.yaw_rad,
    }
}

/// Takes the way and, where the clip has a start to turn back to, the turn of the clip out of the pose.
pub fn hold_hips_over_root(item: &mut WorkItem, scratch: &mut WorkerScratch, clip: &ClipRef) {
    let start_yaw_rad = clip_start_yaw_rad(item, clip, scratch);
    let skeleton = &item.bound.skeleton;
    let joints = &item.bound.joints;
    let pose = &mut item.mesh_run.local_poses;
    let hips = joints.hips.unwrap_or(skeleton.root_joint_index);
    let current = hips_position(skeleton, Some(hips), pose);
    let bind = bind_position(skeleton, hips);
    let to_bind = Vec3::new(bind.x - current.x, 0.0, bind.z - current.z);
    let delta = to_joint_delta(skeleton, hips, pose, to_bind);
    pose[hips as usize].translation += delta;
    if !has_length(clip) {
        return;
    }
    let t_pose_rotation = joints.hips_t_pose_rotation.unwrap_or(Quat::IDENTITY);
    let yaw_rad = hips_yaw_rad(skeleton, joints.hips, t_pose_rotation, pose);
    let turned_rad = wrap_signed_rad(yaw_rad - start_yaw_rad);
    if turned_rad.abs() > 1e-4 {
        turn_joint(
            skeleton,
            pose,
            hips,
            Quat::from_axis_angle(Vec3::Y, -turned_rad),
        );
    }
}

fn has_length(clip: &ClipRef) -> bool {
    clip.duration_sec() > 1e-4
}

fn bind_position(skeleton: &Skeleton, joint: u32) -> Vec3 {
    let joint = &skeleton.joints[joint as usize];
    let parent_of = |parent: Option<u32>| parent.map(|parent| &skeleton.joints[parent as usize]);
    std::iter::successors(parent_of(joint.parent), |joint| parent_of(joint.parent)).fold(
        joint.bind_translation,
        |position, parent| {
            parent.bind_translation + parent.bind_rotation * (parent.bind_scale * position)
        },
    )
}

/// Hands the way that the clip moves its hips to the entity.
pub fn move_entity_by_clip(
    item: &mut WorkItem,
    scratch: &mut WorkerScratch,
    span: &RootMotionSpan,
) {
    let delta = if has_length(&span.clip) && item.playback_delta_sec > 0.0 {
        let start_yaw_rad = clip_start_yaw_rad(item, &span.clip, scratch);
        measure_root_delta(item, span, start_yaw_rad, scratch)
    } else {
        RootDelta::default()
    };
    let translation_m = Vec3::new(delta.translation_m.x, 0.0, delta.translation_m.z);
    let pending = &mut item.run.pending_root_motion;
    pending.add_move(translation_m, delta.yaw_rad);
}

/// The entity takes the step of its clip in the next tick. Until then the pose shows it, so that a planted foot stands
/// still.
pub fn show_pending_step(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some(step) = item.run.pending_root_motion.entity_step else {
        return;
    };
    if step == RootStep::default() {
        return;
    }
    let skeleton = &item.bound.skeleton;
    let hips = item.bound.joints.hips.unwrap_or(skeleton.root_joint_index);
    let pose = &mut item.mesh_run.local_poses;
    compute_model_matrices(skeleton, pose, &mut scratch.model_matrices);
    let step = MotionRoot {
        position_m: step.translation_m,
        yaw_rad: step.yaw_rad,
    };
    step.apply_to(skeleton, hips, &scratch.model_matrices, pose);
}

/// With `additive_reference` the layer adds how far it is from that pose; without, it replaces the pose.
pub fn blend_upper_body_layer(
    pose: &mut [JointTransform],
    layer: &[JointTransform],
    additive_reference: Option<&[JointTransform]>,
    mask: &[f32],
    weight: f32,
) {
    const MIN_WEIGHT: f32 = 1e-4;
    let weight = weight.clamp(0.0, 1.0);
    if weight <= MIN_WEIGHT {
        return;
    }
    for (index, (joint, layer)) in pose.iter_mut().zip(layer).enumerate() {
        let weight = (mask[index] * weight).clamp(0.0, 1.0);
        if weight <= MIN_WEIGHT {
            continue;
        }
        if let Some(reference) = additive_reference.map(|reference| &reference[index]) {
            let turn = (reference.rotation.inverse() * layer.rotation).normalize();
            let turn = Quat::IDENTITY.slerp(turn, weight);
            joint.translation += (layer.translation - reference.translation) * weight;
            joint.rotation = (joint.rotation * turn).normalize();
        } else {
            joint.translation = joint.translation.lerp(layer.translation, weight);
            joint.rotation = joint.rotation.slerp(layer.rotation, weight);
            joint.scale = joint.scale.lerp(layer.scale, weight);
        }
    }
}

pub fn advance_upper_body_layer(item: &mut WorkItem) {
    let shown = item.run.target_upper_body_weight > 1e-3;
    let Some(name) = item.run.target_upper_body_layer.filter(|_| shown) else {
        item.run.active_upper_body_layer = None;
        item.run.upper_body_time_sec = 0.0;
        return;
    };
    let Some(layer) = item.animated.as_ref().map(|animated| &animated.upper_layer) else {
        return;
    };
    let looping = layer.settings.looping;
    if matches!(layer.clip, ClipRef::Failed) && !looping {
        if item.run.active_upper_body_layer.replace(name) != Some(name) {
            finish_upper_body_layer(item, name);
        }
        return;
    }
    if !layer.clip.is_loaded() {
        return;
    }
    let duration_sec = layer.clip.duration_sec();
    let run = &mut *item.run;
    if run.active_upper_body_layer != Some(name) {
        if !looping {
            run.upper_body_time_sec = 0.0;
        }
        run.active_upper_body_layer = Some(name);
    }
    let previous_time_sec = run.upper_body_time_sec;
    run.upper_body_time_sec += item.playback_delta_sec;
    if looping {
        run.upper_body_time_sec = precise_loop_time_sec(run.upper_body_time_sec, duration_sec);
    }
    let time_sec = run.upper_body_time_sec;
    item.upper_body_pose_sec = Some(time_sec);
    let ends_now = !looping
        && item.playback_delta_sec > 0.0
        && duration_sec > 1e-4
        && time_sec >= duration_sec
        && previous_time_sec < duration_sec;
    if ends_now {
        finish_upper_body_layer(item, name);
    }
}

pub fn apply_upper_body_layer(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let layer = item.animated.as_ref().map(|animated| &animated.upper_layer);
    let (Some(layer), Some(time_sec)) = (layer, item.upper_body_pose_sec) else {
        return;
    };
    let settings = layer.settings;
    let skeleton = &*item.bound.skeleton;
    let WorkerScratch {
        pose_c: layer_pose,
        pose_d: reference,
        bone_mask,
        sampling,
        ..
    } = scratch;
    upper_body_mask(
        skeleton,
        item.bound.avatar.as_deref(),
        settings.spine_feather_weight,
        settings.chest_feather_weight,
        bone_mask,
    );
    layer
        .clip
        .sample(skeleton, time_sec, settings.looping, layer_pose, sampling);
    if settings.additive {
        layer.clip.sample(skeleton, 0.0, false, reference, sampling);
    }
    blend_upper_body_layer(
        &mut item.mesh_run.local_poses,
        layer_pose,
        settings.additive.then_some(reference.as_slice()),
        bone_mask,
        item.run.target_upper_body_weight,
    );
}

fn finish_upper_body_layer(item: &mut WorkItem, name: StringId) {
    item.notifies.push(AnimationNotifyMessage {
        event_name: StringId::new(&format!("UpperBodyFinished:{name}")),
        normalized_phase: 1.0,
        locomotion_speed_mps: item.input.locomotion_speed_mps,
        ..AnimationNotifyMessage::default()
    });
    let run = &mut *item.run;
    if run.upper_body_montage == Some(name) {
        run.upper_body_montage = None;
        run.upper_body_time_sec = 0.0;
        run.active_upper_body_layer = None;
    }
}

const HIGHEST_PELVIS_M: f32 = 0.25;
const LOWEST_PELVIS_M: f32 = -(FootPlacementSettings::DEFAULT.max_pelvis_drop_m + 0.17);

/// The lowest a clip brings the ankle while the foot rolls over the ball.
fn lowest_ankle_height_m(joints: &HumanoidJoints) -> f32 {
    (joints.ankle_height_m * 0.6).max(0.0)
}

/// The hips sink as deep as suits the mannequin's legs, scaled to the character's.
fn leg_scale(joints: &HumanoidJoints) -> f32 {
    const MANNEQUIN_LEG_LENGTH_M: f32 = 0.793;
    joints.leg_length_m / MANNEQUIN_LEG_LENGTH_M
}

fn foot_lock_settings(joints: &HumanoidJoints) -> FootLockSettings {
    const CONTACT_MARGIN_M: f32 = 0.035;
    const SWING_SOLE_HEIGHT_M: f32 = 0.04;
    let default = FootLockSettings::default();
    let standing_joint_height_m = if joints.legs[0].toes.is_some() {
        joints.ball_height_m
    } else {
        joints.ankle_height_m
    };
    FootLockSettings {
        ball_contact_height_m: joints.ball_height_m + CONTACT_MARGIN_M,
        ankle_contact_height_m: joints.ankle_height_m + CONTACT_MARGIN_M,
        swing_clearance_m: default
            .swing_clearance_m
            .max(standing_joint_height_m + SWING_SOLE_HEIGHT_M),
        ..default
    }
}

fn locomotion_joints(joints: &HumanoidJoints) -> LocomotionJoints {
    LocomotionJoints {
        hips: joints.hips,
        spine: joints.spine,
        chest: joints.chest.or(joints.upper_chest),
        neck: joints.neck.or(joints.head),
        upper_arms: joints.arms.map(|arm| arm.upper_arm),
        legs: joints.legs.map(|leg| {
            Some(Leg {
                thigh: leg.thigh?,
                calf: leg.calf?,
                foot: leg.foot?,
                toes: leg.toes,
            })
        }),
    }
}

fn locomotion_frame(item: &WorkItem) -> LocomotionFrame {
    let run = &item.run;
    let is_playing = item
        .animated
        .as_ref()
        .is_some_and(|animated| animated.animator.playing);
    LocomotionFrame {
        entity_position: item.place.position_on_ground,
        entity_rotation: item.place.rotation,
        entity_scale: item.place.scale,
        delta_sec: if is_playing {
            item.since_last_pose_sec.max(0.0)
        } else {
            0.0
        },
        grounded: run.active_state == Posture::Grounded
            && run.target_state == Posture::Grounded
            && !item.external_drive,
        crouching: item.input.crouching,
        uses_clip_contacts: run.pose_output.uses_clip_contacts,
        clip_contacts: run.pose_output.clip_contacts,
        foot_floor_m: [0.0; 2],
        foot_ground_normal: [Vec3::Y; 2],
        foot_on_ground: [None; 2],
    }
}

/// How far the entity rose this tick, in the units of its model.
fn rise_m(frame: &LocomotionFrame, velocity_mps: Vec3) -> f32 {
    velocity_mps.y * frame.delta_sec / frame.entity_scale.y.abs().max(0.01)
}

/// The place and the normal of the ground under each foot.
fn found_ground(foot_run: &FootPlacementRuntime) -> [(Vec3, Vec3); 2] {
    [
        (
            foot_run.left_foot_ground_model_m,
            foot_run.left_foot_model_normal,
        ),
        (
            foot_run.right_foot_ground_model_m,
            foot_run.right_foot_model_normal,
        ),
    ]
}

/// Follows the ground that was found under each foot: at once along a slope, softly over a step.
fn track_foot_ground(
    foot_run: Option<&FootPlacementRuntime>,
    frame: &LocomotionFrame,
    velocity_mps: Vec3,
    state: &mut LocomotionAdjustmentState,
) {
    const GROUND_HALF_LIFE_SEC: f32 = 0.04;
    let Some(foot_run) = foot_run else {
        state.foot_ground = None;
        return;
    };
    let found = found_ground(foot_run);
    let Some(grounds) = &mut state.foot_ground else {
        state.foot_ground = Some(found.map(|(place, _)| FootGround {
            height_m: if state.airborne { 0.0 } else { place.y },
            probed: frame.world_position(place),
            velocity_mps: 0.0,
        }));
        return;
    };
    let rise_m = rise_m(frame, velocity_mps);
    for (ground, (place, normal)) in grounds.iter_mut().zip(found) {
        let probed = frame.world_position(place);
        if frame.delta_sec > 0.0 {
            let step = frame.entity_rotation.inverse()
                * probed.offset_from(ground.probed).as_vec3()
                * safe_inverse_scale(frame.entity_scale);
            let slope_m = rise_along_slope_m(normal, step);
            let mut offset_m = ground.height_m - rise_m - place.y
                + slope_m.clamp(step.y.min(0.0), step.y.max(0.0));
            decay_spring(
                &mut offset_m,
                &mut ground.velocity_mps,
                GROUND_HALF_LIFE_SEC,
                frame.delta_sec,
            );
            ground.height_m = place.y + offset_m;
        }
        ground.probed = probed;
    }
}

/// How far the hips must sink at most so that both feet reach the ground. A leg that pushes off behind the body may
/// leave it.
fn pelvis_reach_m(
    joints: &HumanoidJoints,
    legs: &[Option<Leg>; 2],
    travel: Vec3,
    grounds: &[FootGround; 2],
    pose: &PoseEdit,
) -> f32 {
    const STRAIGHT_LEG_RATIO: f32 = 0.975;
    let speed_mps = travel.x.hypot(travel.z);
    let mut lowest_m = 0.0_f32;
    for (leg, ground) in legs.iter().zip(grounds) {
        let Some(leg) = leg else {
            continue;
        };
        let [thigh, calf, foot] =
            [leg.thigh, leg.calf, leg.foot].map(|joint| pose.model_position(joint));
        let length_m = (thigh - calf).length() + (calf - foot).length();
        let reach_m = (length_m * STRAIGHT_LEG_RATIO).max((thigh - foot).length());
        let level_m = (foot.x - thigh.x).hypot(foot.z - thigh.z);
        let ankle_m = ground.height_m + lowest_ankle_height_m(joints).max(foot.y);
        let highest_thigh_m = ankle_m + (reach_m * reach_m - level_m * level_m).max(0.0).sqrt();
        let behind_m =
            ((thigh.x - foot.x) * travel.x + (thigh.z - foot.z) * travel.z) / speed_mps.max(1e-3);
        let pushes_off = behind_m.smoothstep(0.1, 0.35) * speed_mps.smoothstep(0.2, 1.0);
        lowest_m = lowest_m.min((highest_thigh_m - thigh.y) * (1.0 - pushes_off));
    }
    lowest_m
}

/// How far the ground moves the hips.
fn pelvis_ground_offset_m(
    item: &mut WorkItem,
    frame: &LocomotionFrame,
    legs: &[Option<Leg>; 2],
    velocity_mps: Vec3,
) -> f32 {
    const PELVIS_HALF_LIFE_SEC: f32 = 0.06;
    const PELVIS_RISE_HALF_LIFE_SEC: f32 = 0.2;
    let state = &mut item.run.locomotion;
    let Some(foot_run) = item.foot_run else {
        state.pelvis_offset_m = 0.0;
        state.pelvis_offset_velocity_mps = 0.0;
        state.pelvis_reach_m = 0.0;
        return 0.0;
    };
    let mut offset_m = foot_run
        .pelvis_height_offset_m
        .clamp(LOWEST_PELVIS_M, HIGHEST_PELVIS_M);
    let Some(grounds) = &state.foot_ground else {
        state.pelvis_offset_m = offset_m;
        state.pelvis_offset_velocity_mps = 0.0;
        state.pelvis_reach_m = offset_m;
        return offset_m;
    };
    if offset_m < -1e-4 {
        let skeleton = &item.bound.skeleton;
        let mesh_run = &mut *item.mesh_run;
        compute_model_matrices(
            skeleton,
            &mesh_run.local_poses,
            &mut mesh_run.model_matrices,
        );
        let pose = PoseEdit::new(
            skeleton,
            &mut mesh_run.local_poses,
            &mut mesh_run.model_matrices,
        );
        let travel = frame.entity_rotation.inverse() * velocity_mps;
        let reach_m = pelvis_reach_m(&item.bound.joints, legs, travel, grounds, &pose);
        offset_m = offset_m.max(reach_m);
    }
    if frame.delta_sec > 0.0 {
        let held = share_left(frame.delta_sec, PELVIS_RISE_HALF_LIFE_SEC);
        offset_m = offset_m.min(offset_m.lerp(state.pelvis_reach_m, held));
        state.pelvis_reach_m = offset_m;
        let mut shown_m = state.pelvis_offset_m;
        if frame.grounded && !state.airborne {
            // Single steps are softened, but the hips do not lag behind a steady climb.
            let climb_mps = state.climb_velocity_mps.max(Vec3::ZERO);
            shown_m += rise_m(frame, climb_mps) - rise_m(frame, velocity_mps);
        }
        damp_spring(
            &mut shown_m,
            &mut state.pelvis_offset_velocity_mps,
            offset_m,
            PELVIS_HALF_LIFE_SEC,
            frame.delta_sec,
        );
        state.pelvis_offset_m = shown_m.clamp(LOWEST_PELVIS_M, HIGHEST_PELVIS_M);
    }
    state.pelvis_offset_m
}

/// Finds where both feet belong on the ground under them, at the height the clip holds them.
fn find_feet_on_ground(
    foot_run: &FootPlacementRuntime,
    grounds: &[FootGround; 2],
    lowest_ankle_m: f32,
    pelvis_offset_m: f32,
    legs: &[Option<Leg>; 2],
    pose: &PoseEdit,
    frame: &mut LocomotionFrame,
) {
    let found = found_ground(foot_run);
    frame.foot_floor_m = grounds.map(|ground| ground.height_m);
    for (foot, leg) in legs.iter().enumerate() {
        let Some(leg) = leg else {
            continue;
        };
        let (place, normal) = found[foot];
        let ground_m =
            |under: Vec3| grounds[foot].height_m + rise_along_slope_m(normal, under - place);
        let animated = pose.model_position(leg.foot);
        let ankle_m = lowest_ankle_m.max(animated.y - pelvis_offset_m);
        let ankle = animated.lerp(
            animated.with_y(ground_m(animated) + ankle_m),
            foot_run.weight,
        );
        let tilt = Quat::IDENTITY.slerp(tilt_toward(normal), foot_run.weight);
        let rotation = tilt * pose.model_rotation(leg.foot);
        frame.foot_floor_m[foot] = ground_m(ankle + ankle_to_ball(leg, rotation, pose));
        frame.foot_on_ground[foot] = Some(FootOnGround { ankle, rotation });
    }
}

/// Lean, ground, crouch, landing, stride and foot lock, in this order. Leaves the model matrices of the pose.
pub fn apply_locomotion_adjustments(item: &mut WorkItem) {
    if !item.corrects_pose {
        item.run.locomotion = LocomotionAdjustmentState::default();
        let mesh_run = &mut *item.mesh_run;
        compute_model_matrices(
            &item.bound.skeleton,
            &mesh_run.local_poses,
            &mut mesh_run.model_matrices,
        );
        return;
    }
    let mut frame = locomotion_frame(item);
    let bound = item.bound.clone();
    let (skeleton, humanoid) = (&*bound.skeleton, &bound.joints);
    let joints = locomotion_joints(humanoid);
    let foot_run = item
        .foot_run
        .filter(|foot_run| foot_run.active && foot_run.weight > 1e-3);

    let state = &mut item.run.locomotion;
    let motion = state.track_motion(&frame);
    let velocity_mps = motion.velocity_mps;
    if let Some(foot_run) = foot_run {
        frame.foot_ground_normal = found_ground(foot_run).map(|(_, normal)| normal);
    }
    state.lean(
        &LeanSettings::default(),
        &frame,
        &motion,
        &joints,
        skeleton,
        &mut item.mesh_run.local_poses,
    );
    track_foot_ground(foot_run, &frame, velocity_mps, state);

    let pelvis_offset_m = pelvis_ground_offset_m(item, &frame, &joints.legs, velocity_mps);
    let mesh_run = &mut *item.mesh_run;
    if let Some(hips) = joints.hips.filter(|_| pelvis_offset_m.abs() > 1e-4) {
        let offset = Vec3::Y * pelvis_offset_m;
        let delta = to_joint_delta(skeleton, hips, &mesh_run.local_poses, offset);
        mesh_run.local_poses[hips as usize].translation += delta;
    }

    compute_model_matrices(
        skeleton,
        &mesh_run.local_poses,
        &mut mesh_run.model_matrices,
    );
    let pose = &mut PoseEdit::new(
        skeleton,
        &mut mesh_run.local_poses,
        &mut mesh_run.model_matrices,
    );
    let state = &mut item.run.locomotion;
    let crouch = CrouchSettings::default();
    let crouch = CrouchSettings {
        hips_drop_m: crouch.hips_drop_m * leg_scale(humanoid),
        hips_back_m: crouch.hips_back_m * leg_scale(humanoid),
        ..crouch
    };
    state.crouch(&crouch, &frame, &joints, pose);
    let landing = LandingSettings::default();
    let landing = LandingSettings {
        max_drop_m: landing.max_drop_m * leg_scale(humanoid),
        ..landing
    };
    state.absorb_landing(&landing, &frame, velocity_mps, &joints, pose);
    if frame.delta_sec > 0.0 {
        state.airborne = !frame.grounded;
    }

    let shown = &item.run.pose_output;
    fit_steps_to_travel(
        state,
        item.input,
        shown,
        &frame,
        velocity_mps,
        &joints,
        pose,
    );

    if let Some((foot_run, grounds)) = foot_run.zip(state.foot_ground) {
        let lowest_ankle_m = lowest_ankle_height_m(humanoid);
        find_feet_on_ground(
            foot_run,
            &grounds,
            lowest_ankle_m,
            pelvis_offset_m,
            &joints.legs,
            pose,
            &mut frame,
        );
    }
    state.lock_feet(&foot_lock_settings(humanoid), &frame, &joints, pose);
}

fn fit_steps_to_travel(
    state: &mut LocomotionAdjustmentState,
    input: &LocomotionInputRuntime,
    shown: &LocomotionPoseOutput,
    frame: &LocomotionFrame,
    velocity_mps: Vec3,
    joints: &LocomotionJoints,
    pose: &mut PoseEdit,
) {
    let mut way = shown.clip_direction;
    if way == Vec2::ZERO {
        let travel = frame.entity_rotation.inverse() * velocity_mps;
        way = Vec2::new(travel.x, travel.z)
            .try_normalize()
            .unwrap_or(yaw_forward_xz(0.0));
    }
    let mut settings = StrideWarpingSettings::default();
    if input.wall_ahead_m.is_some() {
        // A longer step would end in the wall.
        settings.max_stride_ratio = 1.0;
    }
    let clip_speed_mps = shown.clip_speed_mps;
    state.warp_stride(
        &settings,
        frame,
        velocity_mps,
        way,
        clip_speed_mps,
        joints,
        pose,
    );
}

pub fn apply_look_at_and_hand_ik(item: &mut WorkItem) {
    let joints = &item.bound.joints;
    let mesh_run = &mut *item.mesh_run;
    let pose = &mut PoseEdit::new(
        &item.bound.skeleton,
        &mut mesh_run.local_poses,
        &mut mesh_run.model_matrices,
    );
    let to_model = |position: WorldPosition| {
        let from_entity = position.offset_from(item.place.position).as_vec3();
        (item.place.rotation.inverse() * from_entity) * safe_inverse_scale(item.place.scale)
    };
    let look_at = item.look_at.filter(|look_at| look_at.weight > 1e-3);
    if let Some((look_at, head)) = look_at.zip(joints.head) {
        let ik = LookAtIk {
            upper_chest: joints.upper_chest,
            neck: joints.neck,
            head,
            eyes: [joints.left_eye, joints.right_eye],
            target: to_model(look_at.target_world_position),
            weight: look_at.weight,
            max_yaw_rad: look_at.max_yaw_deg.0.to_radians(),
            max_pitch_rad: look_at.max_pitch_deg.0.to_radians(),
            head_t_pose_rotation: joints.head_t_pose_rotation,
        };
        solve_look_at(&ik, pose);
    }
    let Some(hands) = item.hand_ik.filter(|hands| hands.weight > 1e-3) else {
        return;
    };
    let defaults = HandIk::default();
    let reaches = [
        (
            hands.left_target_model_m,
            hands.left_pole_model_direction,
            defaults.left_pole_model_direction,
        ),
        (
            hands.right_target_model_m,
            hands.right_pole_model_direction,
            defaults.right_pole_model_direction,
        ),
    ];
    for (arm, (target, elbow_direction, default_direction)) in joints.arms.iter().zip(reaches) {
        let elbow_direction = if elbow_direction.length() > 1e-4 {
            elbow_direction
        } else {
            default_direction
        };
        reach_with_arm(arm, target, elbow_direction.normalize(), hands.weight, pose);
    }
}

fn reach_with_arm(
    arm: &ArmJoints,
    target: Vec3,
    elbow_direction: Vec3,
    weight: f32,
    pose: &mut PoseEdit,
) {
    let (Some(root), Some(mid), Some(end)) = (arm.upper_arm, arm.lower_arm, arm.hand) else {
        return;
    };
    let ik = TwoBoneIk {
        root,
        mid,
        end,
        target,
        bend: Bend::Toward(elbow_direction),
        end_goal: EndGoal::Follow,
        weight,
    };
    solve_two_bone_ik(&ik, pose);
}
