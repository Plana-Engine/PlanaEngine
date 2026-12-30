//! The pose of an animation graph: the clip of a state, or the clips of the walk blended for the velocity.

use std::mem::take;

use plana_core::math::{Mat4, Vec2, Vec3, yaw_forward_xz, yaw_rad_of_xz};

use crate::clips::{ClipRef, LocomotionSample};
use crate::components::{AnimationNotifyMessage, LocomotionInputRuntime, Posture};
use crate::evaluation::{PlayedGraph, PlayedLanding, RootMotionSpan, WorkItem};
use crate::graph::blend_space_weights;
use crate::inertialization::share_left;
use crate::motion::RootHistory;
use crate::motion_matching_pose::{
    Matching, advance_matched_clip, fade_root_offset, motion_goal, sample_motion_matching_pose,
    steady_gait_starts,
};
use crate::pose::{JointTransform, compute_model_matrices};
use crate::pose_evaluation::hold_pose_while_loading;
use crate::runtime::{AnimatorRuntime, Landing};
use crate::sampling::{blend_pose_toward, sample_morph_weights, write_bind_pose};
use crate::scratch::WorkerScratch;
use crate::turn_around::FootPoseFeature;
use crate::turn_around_pose::apply_turn_around_pose;

pub(crate) const CLIP_PROBE_STEP_SEC: f32 = 1.0 / 60.0;
const MIN_BLEND_WEIGHT: f32 = 1e-4;

/// The hips, the left and the right foot.
pub(crate) fn hips_and_feet(item: &WorkItem) -> Option<[u32; 3]> {
    let joints = &item.bound.joints;
    Some([joints.hips?, joints.legs[0].foot?, joints.legs[1].foot?])
}

/// Both of the last two poses are there to tell how the shown character moves.
pub(crate) fn knows_shown_motion(item: &WorkItem) -> bool {
    let joint_count = item.skeleton().joints.len();
    [
        &item.mesh_run.local_poses,
        item.last_base_pose(),
        &item.run.previous_base_poses,
    ]
    .iter()
    .all(|pose| pose.len() == joint_count)
}

pub(crate) fn asks_to_move(item: &WorkItem) -> bool {
    item.input.local_move_input.length() > 0.05
}

/// Blends from the pose shown last to whatever plays from now on.
pub(crate) fn start_transition(item: &mut WorkItem) {
    let mut shown = take(&mut item.run.frozen_transition_pose);
    shown.clear();
    shown.extend_from_slice(item.last_base_pose());
    item.run.frozen_transition_pose = shown;
    item.run.pending_inertialization = true;
}

/// The hips and the feet of a pose in model space.
pub(crate) fn feature_joints(
    item: &WorkItem,
    joints: [u32; 3],
    pose: &[JointTransform],
    model_matrices: &mut Vec<Mat4>,
) -> [Mat4; 3] {
    compute_model_matrices(item.skeleton(), pose, model_matrices);
    joints.map(|joint| model_matrices[joint as usize])
}

/// Where the feet are under the hips and how fast they move, from two poses in the order of time.
pub(crate) fn measure_foot_pose(
    item: &WorkItem,
    joints: [u32; 3],
    poses: [&[JointTransform]; 2],
    delta_sec: f32,
    model_matrices: &mut Vec<Mat4>,
) -> FootPoseFeature {
    let [before_m, now_m] = poses.map(|pose| {
        let [hips, left, right] =
            feature_joints(item, joints, pose, model_matrices).map(|joint| joint.w_axis.truncate());
        let ground = Vec3::new(hips.x, 0.0, hips.z);
        [left - ground, right - ground]
    });
    FootPoseFeature {
        positions_m: now_m,
        velocities_mps: [0, 1].map(|foot| (now_m[foot] - before_m[foot]) / delta_sec.max(1e-4)),
    }
}

pub(crate) fn shown_foot_pose(
    item: &WorkItem,
    joints: [u32; 3],
    scratch: &mut WorkerScratch,
) -> FootPoseFeature {
    measure_foot_pose(
        item,
        joints,
        [&item.run.previous_base_poses, item.last_base_pose()],
        item.run.since_previous_base_pose_sec,
        &mut scratch.model_matrices,
    )
}

fn clip_foot_pose(
    item: &WorkItem,
    joints: [u32; 3],
    clip: &ClipRef,
    [before_sec, now_sec]: [f32; 2],
    looping: bool,
    delta_sec: f32,
    scratch: &mut WorkerScratch,
) -> FootPoseFeature {
    let WorkerScratch {
        pose_a: before,
        pose_b: now,
        model_matrices,
        sampling,
        ..
    } = scratch;
    clip.sample(item.skeleton(), before_sec, looping, before, sampling);
    clip.sample(item.skeleton(), now_sec, looping, now, sampling);
    measure_foot_pose(item, joints, [before, now], delta_sec, model_matrices)
}

/// `shown` as it was one step earlier, for a clip that moved from `before` to `now`.
pub fn step_pose_back(
    now: &[JointTransform],
    before: &[JointTransform],
    shown: &[JointTransform],
    previous: &mut Vec<JointTransform>,
) {
    previous.clear();
    previous.extend_from_slice(shown);
    for ((previous, now), before) in previous.iter_mut().zip(now).zip(before) {
        previous.rotation =
            (before.rotation * now.rotation.inverse() * previous.rotation).normalize();
        previous.translation += before.translation - now.translation;
    }
}

pub fn plays_state_clip(item: &WorkItem) -> bool {
    let has_samples = item
        .graph()
        .is_some_and(|played| !played.samples().is_empty());
    item.run.active_state != Posture::Grounded || (Matching::of(item).is_none() && !has_samples)
}

/// The landing that is over the walk, once its clip is loaded.
fn playing_landing<'i, 'a>(
    item: &'i WorkItem<'a>,
) -> Option<(Landing, &'i PlayedLanding<'a>, &'a ClipRef)> {
    let landing = item.run.landing?;
    let played = item.graph()?.landing.as_ref()?;
    let clip = played.clip(landing.moving_clip);
    clip.is_loaded().then_some((landing, played, clip))
}

/// The landing clip of a running jump runs on after the jump. A character asked to stop or to walk does not.
pub fn leave_landing_early(item: &mut WorkItem) {
    let Some(played) = item.graph().and_then(|graph| graph.landing.as_ref()) else {
        return;
    };
    let settings = played.settings;
    let slows_down = motion_goal(item.input).speed_mps < settings.moving_min_speed_mps;
    let landing = item.run.landing.as_mut();
    if let Some(landing) = landing.filter(|landing| slows_down && landing.moving_clip.is_some()) {
        let end_sec = landing.time_sec.max(settings.moving_leave_sec) + settings.blend_out_sec;
        landing.end_sec = landing.end_sec.min(end_sec);
    }
}

pub fn land_clip_starts_to_fade(item: &WorkItem) -> bool {
    let Some((landing, played, clip)) = playing_landing(item) else {
        return false;
    };
    let fade_start_sec = landing.end_sec.min(clip.duration_sec()) - played.settings.blend_out_sec;
    landing.time_sec >= fade_start_sec
        && landing.time_sec - item.playback_delta_sec < fade_start_sec
}

/// None before a landing and once its clip has faded out.
pub fn land_pose_weight(
    landing_time_sec: f32,
    landing_end_sec: f32,
    blend_out_sec: f32,
) -> Option<f32> {
    let weight = ((landing_end_sec - landing_time_sec) / blend_out_sec).clamp(0.0, 1.0);
    (weight > 0.0).then_some(weight)
}

/// The landing clip, its time and its weight over the walk. None once it has faded out.
fn shown_landing(item: &WorkItem) -> Option<(ClipRef, f32, f32)> {
    let (landing, played, clip) = playing_landing(item)?;
    let end_sec = landing.end_sec.min(clip.duration_sec());
    let weight = land_pose_weight(landing.time_sec, end_sec, played.settings.blend_out_sec)?;
    (item.run.active_state == Posture::Grounded).then(|| (clip.clone(), landing.time_sec, weight))
}

pub fn end_landing(item: &mut WorkItem) {
    if shown_landing(item).is_none() {
        item.run.landing = None;
        item.cache.last_landing_clip_path.clear();
    }
}

pub fn blend_land_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some((clip, time_sec, weight)) = shown_landing(item) else {
        return;
    };
    if let Some(clip) = clip.clip() {
        item.cache
            .last_landing_clip_path
            .clone_from(&clip.logical_path);
    }
    if weight > 0.5 {
        item.run.pose_output.clip_contacts = [false; 2];
    }
    clip.sample(
        &item.bound.skeleton,
        time_sec,
        false,
        &mut scratch.pose_a,
        &mut scratch.sampling,
    );
    blend_pose_toward(&mut item.mesh_run.local_poses, &scratch.pose_a, weight);
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct AirPose {
    pub weight: f32,
    /// From the start to the end of the clip.
    pub clip_fraction: f32,
}

/// The clip of the air shows the rise at its start and the fall at its end.
pub fn air_pose(
    since_air_start_sec: f32,
    blend_sec: f32,
    vertical_speed_mps: f32,
    rise_speed_mps: f32,
    fall_speed_mps: f32,
) -> AirPose {
    let fallen = (rise_speed_mps - vertical_speed_mps) / (rise_speed_mps + fall_speed_mps);
    AirPose {
        weight: (since_air_start_sec / blend_sec).clamp(0.0, 1.0),
        clip_fraction: fallen.clamp(0.0, 1.0),
    }
}

fn blend_air_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some(played) = item.graph() else {
        return;
    };
    let Some(phase) = played.state.air.as_ref() else {
        return;
    };
    if !played.air_clip.is_loaded() {
        return;
    }
    let air = air_pose(
        item.run.state_local_time_sec - phase.start_sec,
        phase.blend_sec,
        item.input.vertical_speed_mps,
        phase.rise_speed_mps,
        phase.fall_speed_mps,
    );
    played.air_clip.sample(
        item.skeleton(),
        air.clip_fraction * played.air_clip.duration_sec(),
        false,
        &mut scratch.pose_a,
        &mut scratch.sampling,
    );
    blend_pose_toward(&mut item.mesh_run.local_poses, &scratch.pose_a, air.weight);
}

pub fn state_start_sec(item: &WorkItem) -> f32 {
    let run = &item.run;
    let lands_hard =
        run.active_state == Posture::Jumping && run.target_state == Posture::CustomState;
    if lands_hard {
        // The clip moves the entity from its first tick on, or a runner would stop for a tick.
        return item.playback_delta_sec;
    }
    match item.graph() {
        Some(played) if item.input.falling => played.state.fall_start_sec,
        Some(played) => played
            .state
            .air
            .as_ref()
            .map_or(0.0, |air| (air.start_sec - item.input.takeoff_sec).max(0.0)),
        None => 0.0,
    }
}

/// The clip of the state whose feet start nearest to those shown, for a character that moves.
pub fn choose_moving_state_clip(
    item: &WorkItem,
    start_sec: f32,
    scratch: &mut WorkerScratch,
) -> Option<usize> {
    let played = item.graph()?;
    let joints = hips_and_feet(item)?;
    if item.input.locomotion_speed_mps < played.state.moving_speed_mps || !knows_shown_motion(item)
    {
        return None;
    }
    let shown = shown_foot_pose(item, joints, scratch);
    (played.moving_clips.iter().enumerate())
        .filter(|(_, moving)| moving.clip.is_loaded())
        .filter(|(_, moving)| item.input.falling || !moving.only_falls)
        .map(|(index, moving)| {
            let clip = &moving.clip;
            let times_sec = [start_sec, start_sec + CLIP_PROBE_STEP_SEC];
            let step_sec = CLIP_PROBE_STEP_SEC;
            let start = clip_foot_pose(item, joints, clip, times_sec, false, step_sec, scratch);
            (index, shown.distance_m(&start))
        })
        .min_by(|(_, a_m), (_, b_m)| a_m.total_cmp(b_m))
        .map(|(index, _)| index)
}

/// A character that turns into its way walks forward. One that keeps its facing walks the way it goes.
fn blend_space_velocity(input: &LocomotionInputRuntime) -> Vec2 {
    let velocity_mps = input.local_move_velocity_xz_mps;
    if input.local_facing_yaw_rad.is_some() {
        return velocity_mps;
    }
    let forward = yaw_forward_xz(0.0);
    if velocity_mps.dot(velocity_mps) <= 1e-4 && input.locomotion_speed_mps > 0.02 {
        forward * input.locomotion_speed_mps
    } else if input.local_move_input.length() > 0.05 {
        forward * velocity_mps.length()
    } else {
        velocity_mps
    }
}

fn is_moving_clip(sample: &LocomotionSample) -> bool {
    !sample.is_standing() && sample.clip.is_loaded()
}

fn find_heaviest_moving_clip<'a>(
    samples: &'a [LocomotionSample],
    weights: &[f32],
) -> Option<&'a LocomotionSample> {
    let weighted = samples.iter().zip(weights);
    weighted
        .filter(|(sample, _)| is_moving_clip(sample))
        .min_by(|(_, a), (_, b)| b.total_cmp(a))
        .map(|(sample, _)| sample)
}

fn find_closest_moving_clip(
    samples: &[LocomotionSample],
    velocity_mps: Vec2,
) -> Option<&LocomotionSample> {
    let off_mps = |sample: &LocomotionSample| (sample.velocity - velocity_mps).length();
    let moving = samples.iter().filter(|sample| is_moving_clip(sample));
    moving.min_by(|a, b| off_mps(a).total_cmp(&off_mps(b)))
}

/// The foot on the side of a wide turn swings first.
fn steps_into_turn(intent: Vec2, first_step_turn_rad: f32, feet: &FootPoseFeature) -> bool {
    if yaw_rad_of_xz(intent).abs() <= first_step_turn_rad {
        return true;
    }
    let foot_on_turn_side = usize::from(intent.x >= 0.0);
    let forward_mps = |foot: usize| feet.velocities_mps[foot].dot(Vec3::NEG_Z);
    forward_mps(foot_on_turn_side) > forward_mps(1 - foot_on_turn_side)
}

/// Goes on with the walk where its feet are nearest to those shown.
pub fn match_phase_to_shown_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    match_phase(item, WalkEntry::FromMotion, scratch);
}

#[derive(Clone, Copy, PartialEq)]
enum WalkEntry {
    FromStanding,
    FromMotion,
}

fn match_phase(item: &mut WorkItem, entry: WalkEntry, scratch: &mut WorkerScratch) {
    const PHASE_STEPS: u8 = 24;
    if !knows_shown_motion(item) {
        return;
    }
    let (Some(played), Some(joints)) = (item.graph(), hips_and_feet(item)) else {
        return;
    };
    let weights = &item.run.blend_weights;
    let sample = if weights.is_empty() || entry == WalkEntry::FromStanding {
        let velocity_mps = blend_space_velocity(item.input);
        find_closest_moving_clip(played.samples(), velocity_mps)
    } else {
        find_heaviest_moving_clip(played.samples(), weights)
    };
    let Some(LocomotionSample { clip, .. }) = sample else {
        return;
    };
    let first_step_turn_rad = played.graph.first_step_turn_deg.0.to_radians();
    let duration_sec = clip.duration_sec();
    let delta_sec = item.playback_delta_sec;
    let shown = shown_foot_pose(item, joints, scratch);
    let mut nearest_m = f32::INFINITY;
    let mut nearest_phase = None;
    for step in 0..PHASE_STEPS {
        let phase = f32::from(step) / f32::from(PHASE_STEPS);
        let time_sec = phase * duration_sec;
        let times_sec = [time_sec + duration_sec - delta_sec, time_sec];
        let mut feet = clip_foot_pose(item, joints, clip, times_sec, true, delta_sec, scratch);
        if entry == WalkEntry::FromStanding {
            if !steps_into_turn(item.input.local_move_input, first_step_turn_rad, &feet) {
                continue;
            }
            feet.velocities_mps = shown.velocities_mps;
        }
        let distance_m = shown.distance_m(&feet);
        if distance_m < nearest_m {
            nearest_m = distance_m;
            nearest_phase = Some(phase);
        }
    }
    if let Some(phase) = nearest_phase {
        item.run.normalized_phase = phase;
    }
}

fn match_first_step(
    item: &mut WorkItem,
    samples: &[LocomotionSample],
    velocity_mps: Vec2,
    scratch: &mut WorkerScratch,
) {
    const START_SPEED_MPS: f32 = 0.05;
    const STANDING_WEIGHT: f32 = 0.001;
    let weights = &item.run.blend_weights;
    if item.playback_delta_sec <= 0.0
        || velocity_mps.length() < START_SPEED_MPS
        || weights.len() != samples.len()
    {
        return;
    }
    let weighted = samples.iter().zip(weights);
    let moving_weight: f32 = weighted
        .filter(|(sample, _)| !sample.is_standing())
        .map(|(_, weight)| weight)
        .sum();
    if moving_weight < STANDING_WEIGHT {
        match_phase(item, WalkEntry::FromStanding, scratch);
    }
}

pub fn update_steady_gait_blend(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    if steady_gait_starts(item) {
        item.run.blend_weights.clear();
        match_phase_to_shown_pose(item, scratch);
    }
}

fn smooth_blend_weights(
    half_life_sec: f32,
    delta_sec: f32,
    run: &mut AnimatorRuntime,
    weights: &mut Vec<f32>,
) {
    if half_life_sec <= 1e-4 || run.blend_weights.len() != weights.len() {
        run.blend_weights.clone_from(weights);
        run.blend_weights_leading.clone_from(weights);
        return;
    }
    let follow = 1.0 - share_left(delta_sec.max(0.0), half_life_sec);
    let shown = run
        .blend_weights
        .iter_mut()
        .zip(&mut run.blend_weights_leading);
    for (weight, (shown, leading)) in weights.iter_mut().zip(shown) {
        *leading += (*weight - *leading) * follow;
        *shown += (*leading - *shown) * follow;
        *weight = *shown;
    }
}

fn blended_velocity(samples: &[LocomotionSample], weights: &[f32]) -> Vec2 {
    let weighted = samples.iter().zip(weights);
    weighted.fold(Vec2::ZERO, |sum, (sample, &weight)| {
        sum + sample.velocity * weight
    })
}

fn blended_cycle_sec(samples: &[LocomotionSample], weights: &[f32]) -> f32 {
    let mut duration_sec = 0.0;
    let mut moving_weight = 0.0;
    for (sample, &weight) in samples.iter().zip(weights) {
        let clip_sec = sample.clip.duration_sec();
        if weight > MIN_BLEND_WEIGHT && !sample.is_standing() && clip_sec > 0.05 {
            duration_sec += weight * (clip_sec / sample.playback_scale.max(0.1));
            moving_weight += weight;
        }
    }
    if moving_weight > 1e-3 {
        duration_sec / moving_weight
    } else {
        1.0
    }
}

/// Whether a cycle went past `threshold`, also over its end.
fn passes_phase(from: f32, to: f32, threshold: f32) -> bool {
    if (to - from).abs() <= 1e-6 {
        false
    } else if to > from {
        from < threshold && threshold <= to
    } else {
        threshold > from || threshold <= to
    }
}

fn send_locomotion_notifies(item: &mut WorkItem, from_phase: f32, speed_mps: f32) {
    let Some(graph) = item.graph().map(|played| played.graph) else {
        return;
    };
    let phase = item.run.normalized_phase;
    let due = graph.locomotion_notifies.iter().filter(|notify| {
        speed_mps >= notify.min_speed_mps
            && passes_phase(from_phase, phase, notify.normalized_phase)
    });
    item.notifies
        .extend(due.map(|notify| AnimationNotifyMessage {
            event_name: notify.event_name,
            normalized_phase: phase,
            locomotion_speed_mps: speed_mps,
            ..AnimationNotifyMessage::default()
        }));
}

/// The first clip that is seen also sets the morph targets.
fn blend_samples(
    item: &mut WorkItem,
    samples: &[LocomotionSample],
    weights: &[f32],
    scratch: &mut WorkerScratch,
) {
    let skeleton = &item.bound.skeleton;
    let pose = &mut item.mesh_run.local_poses;
    let run = &*item.run;
    let mut blended_weight = 0.0;
    let seen = samples.iter().zip(weights);
    for (sample, &weight) in seen.filter(|(_, weight)| **weight > MIN_BLEND_WEIGHT) {
        let clip = &sample.clip;
        let time_sec = if is_moving_clip(sample) {
            run.normalized_phase * clip.duration_sec()
        } else {
            run.current_time_sec
        };
        if blended_weight == 0.0 {
            clip.sample(skeleton, time_sec, true, pose, &mut scratch.sampling);
            if let Some(clip) = clip.clip() {
                sample_morph_weights(clip, time_sec, true, &mut item.cache.clip_morphs);
            }
            blended_weight = weight;
            continue;
        }
        let WorkerScratch {
            pose_a, sampling, ..
        } = &mut *scratch;
        clip.sample(skeleton, time_sec, true, pose_a, sampling);
        blended_weight += weight;
        blend_pose_toward(pose, pose_a, weight / blended_weight);
    }
    if blended_weight == 0.0 {
        write_bind_pose(skeleton, pose);
    }
}

fn advance_blend_space(
    item: &mut WorkItem,
    samples: &[LocomotionSample],
    blend_half_life_sec: f32,
    scratch: &mut WorkerScratch,
) {
    let delta_sec = item.playback_delta_sec;
    if item.run.motion_matching.plays_blend_space {
        fade_root_offset(item);
    }
    let wanted_mps = blend_space_velocity(item.input);
    match_first_step(item, samples, wanted_mps, scratch);
    let velocities = &mut scratch.blend_velocities;
    velocities.clear();
    velocities.extend(samples.iter().map(|sample| sample.velocity));
    let mut weights = take(&mut scratch.blend_weights);
    blend_space_weights(velocities, wanted_mps, &mut weights);
    smooth_blend_weights(blend_half_life_sec, delta_sec, item.run, &mut weights);
    item.cache.last_blend_weights.clone_from(&weights);

    let clip_velocity_mps = blended_velocity(samples, &weights);
    let shown = &mut item.run.pose_output;
    shown.clip_speed_mps = clip_velocity_mps.length();
    if shown.clip_speed_mps > 0.1 {
        shown.clip_direction = clip_velocity_mps / shown.clip_speed_mps;
    }

    let from_phase = item.run.normalized_phase;
    let cycle_sec = blended_cycle_sec(samples, &weights);
    if cycle_sec > 1e-4 && delta_sec != 0.0 {
        let phase = (from_phase + delta_sec / cycle_sec) % 1.0;
        item.run.normalized_phase = if phase < 0.0 { phase + 1.0 } else { phase };
    }
    if delta_sec > 0.0 {
        let speed_mps = item.input.locomotion_speed_mps.max(wanted_mps.length());
        send_locomotion_notifies(item, from_phase, speed_mps);
    }
    scratch.blend_weights = weights;
}

fn sample_state_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some(played) = item.graph() else {
        return;
    };
    let (looping, state_clip) = (played.state.looping, played.state_clip.clone());
    let time_sec = item.run.state_local_time_sec;
    if hold_pose_while_loading(item, &state_clip) {
        return;
    }
    state_clip.sample(
        &item.bound.skeleton,
        time_sec,
        looping,
        &mut item.mesh_run.local_poses,
        &mut scratch.sampling,
    );
    if let Some(clip) = state_clip.clip() {
        sample_morph_weights(clip, time_sec, looping, &mut item.cache.clip_morphs);
        item.cache
            .last_active_clip_path
            .clone_from(&clip.logical_path);
    }
    blend_air_pose(item, scratch);
}

fn state_clip_span(item: &WorkItem) -> Option<RootMotionSpan> {
    let played = item.graph()?;
    let time_sec = item.run.state_local_time_sec;
    (played.state.extract_root_motion && played.state_clip.is_loaded()).then(|| RootMotionSpan {
        clip: played.state_clip.clone(),
        previous_time_sec: (time_sec - item.playback_delta_sec).max(0.0),
        time_sec,
        looping: played.state.looping,
    })
}

fn playing_matching<'a>(item: &WorkItem<'a>) -> Option<Matching<'a>> {
    Matching::of(item).filter(|_| !item.run.motion_matching.plays_blend_space)
}

/// Returns the span of the clip whose hips move the entity, if one does.
pub fn advance_graph(item: &mut WorkItem, scratch: &mut WorkerScratch) -> Option<RootMotionSpan> {
    if item.run.active_state != Posture::Grounded {
        fade_root_offset(item);
        let run = &mut *item.run;
        run.motion_matching.playing = None;
        run.motion_matching.history = RootHistory::default();
        run.blend_weights.clear();
        return state_clip_span(item);
    }
    if let Some(matching) = playing_matching(item) {
        advance_matched_clip(item, &matching);
        return None;
    }
    let played = item.graph()?;
    let (samples, graph) = (played.samples(), played.graph);
    if samples.is_empty() {
        return state_clip_span(item);
    }
    advance_blend_space(item, samples, graph.blend_weight_half_life_sec, scratch);
    None
}

pub fn sample_graph_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    if plays_state_clip(item) {
        sample_state_pose(item, scratch);
    } else if let Some(matching) = playing_matching(item) {
        sample_motion_matching_pose(item, &matching, scratch);
    } else if let Some(samples) = item.graph().map(PlayedGraph::samples) {
        let weights = take(&mut item.run.blend_weights);
        blend_samples(item, samples, &weights, scratch);
        item.run.blend_weights = weights;
        apply_turn_around_pose(item, scratch);
    }
}
