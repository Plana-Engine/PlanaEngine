//! What a character goes through in one tick, from the state it is in to the pose it shows.

use plana_asset::humanoid::ExpressionPreset;
use plana_core::math::{FloatExt, Mat4, Quat, Vec2, Vec3, extract_rotation};
use plana_core::string_id::StringId;

use crate::clip_channels::{clip_time_sec, precise_loop_time_sec};
use crate::clips::ClipRef;
use crate::components::{AnimationNotifyMessage, Posture};
use crate::evaluation::{Player, Posing, RootMotionSpan, WorkItem};
use crate::graph::upper_body_mask;
use crate::inertialization::PoseChange;
use crate::locomotion_adjustment::LocomotionAdjustmentState;
use crate::locomotion_pose::{
    advance_graph, blend_land_pose, choose_moving_state_clip, end_landing, leave_landing_early,
    match_phase_to_shown_pose, plays_state_clip, sample_graph_pose, start_transition,
    state_start_sec, update_steady_gait_blend,
};
use crate::mmd_rig_solver::{apply_appends_again, sample_mmd_ik_enabled, solve_mmd_rig};
use crate::motion::{MotionRoot, RootHistory, TrajectoryState};
use crate::motion_matching_pose::{
    advance_motion_matching, begin_motion_jump_inertialization, jumps_between_motions,
    predict_trajectory,
};
use crate::pose::{compute_model_matrices, compute_skinning_matrices};
use crate::pose_adjustment::{
    advance_upper_body_layer, apply_locomotion_adjustments, apply_look_at_and_hand_ik,
    apply_upper_body_layer, hold_hips_over_root, move_entity_by_clip, show_pending_step,
};
use crate::runtime::{AnimatorRuntime, Landing, LocomotionPoseOutput};
use crate::sampling::{accumulate_morph_weight, sample_morph_weights, write_bind_pose};
use crate::scratch::WorkerScratch;
use crate::spring_bone::{SpringBoneStep, SwungPose};
use crate::turn_around_pose::update_turn_around;

pub fn evaluate(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    advance(item, scratch);
    if item.posing == Posing::Now {
        pose(item, scratch);
    } else {
        leave_out_pose(item);
    }
}

/// What the game can notice: the state, the clocks, the way that a clip moves the entity, and events. It must not
/// depend on whether somebody sees the character.
fn advance(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    forget_motion_before_teleport(item);
    item.run.pose_output = LocomotionPoseOutput {
        pose_jump_count: item.run.pose_output.pose_jump_count,
        ..LocomotionPoseOutput::default()
    };
    let shows_ragdoll = item.animated.is_none() || item.run.target_state == Posture::Ragdoll;
    item.hold_ragdoll_pose = item.run.ragdoll_driven && shows_ragdoll;
    if !item.hold_ragdoll_pose {
        item.run.ragdoll_driven = false;
        if item.animated.is_some() {
            advance_state(item, scratch);
        }
    }
    predict_trajectory(item);
    if item.animated_pose {
        advance_motion_matching(item, scratch);
        advance_clips(item, scratch);
    }
}

fn advance_clips(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    item.cache.last_blend_weights.clear();
    item.root_motion = match item.animated.as_ref().map(|animated| &animated.player) {
        Some(Player::Clip(_)) => played_clip_span(item),
        Some(Player::Graph(_)) => {
            let span = advance_graph(item, scratch);
            end_landing(item);
            span
        }
        _ => None,
    };
    if let Some(span) = item.root_motion.clone() {
        move_entity_by_clip(item, scratch, &span);
    }
    if item.playback_delta_sec > 0.0 {
        finish_full_body_montage(item);
    }
    advance_upper_body_layer(item);
}

fn pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let mesh_run = &mut *item.mesh_run;
    std::mem::swap(
        &mut mesh_run.previous_morph_weights,
        &mut mesh_run.morph_weights,
    );
    mesh_run.morph_weights.clear();
    item.cache.clip_morphs.clear();
    if item.animated_pose {
        pose_from_clips(item, scratch);
        apply_locomotion_adjustments(item);
        apply_look_at_and_hand_ik(item);
        follow_adjusted_bones(item, scratch);
        let mesh_run = &mut *item.mesh_run;
        compute_skinning_matrices(
            &item.bound.skeleton,
            &mesh_run.model_matrices,
            mesh_run.skinning_matrices.edit(),
        );
        item.matrices_current = true;
    } else if !item.hold_ragdoll_pose {
        let joint_count = item.skeleton().joints.len();
        if item.animated.is_none() || item.mesh_run.local_poses.len() != joint_count {
            write_bind_pose(&item.bound.skeleton, &mut item.mesh_run.local_poses);
        }
    }
    make_matrices_current(item);
    swing_bones(item);
    replace_broken_pose(item);
    show_morphs(item);
}

fn leave_out_pose(item: &mut WorkItem) {
    // A hard landing asks for it.
    let falls = item.run.active_state != Posture::Grounded;
    let fall_speed_mps = (-item.input.vertical_speed_mps).max(0.0);
    if falls {
        item.run.locomotion.fall_speed_mps = fall_speed_mps;
    }
    if item.posing == Posing::NextTick {
        if jumps_between_motions(item) && !item.run.pending_inertialization {
            start_transition(item);
        }
        return;
    }
    // Shown again, it starts from the pose it has then, as after a teleport.
    let run = &mut *item.run;
    run.locomotion = LocomotionAdjustmentState {
        fall_speed_mps: if falls { fall_speed_mps } else { 0.0 },
        ..LocomotionAdjustmentState::default()
    };
    run.base_poses.clear();
    run.previous_base_poses.clear();
    run.frozen_transition_pose.clear();
    run.pending_inertialization = false;
    run.inertialization.active = false;
    if let Some(spring) = &mut item.spring {
        spring.run.simulation.reset();
    }
}

/// What the body did before a teleport must not be read as motion to the new place, however near it is.
fn forget_motion_before_teleport(item: &mut WorkItem) {
    let run = &mut *item.run;
    if run.teleport_serial == item.place.teleport_serial {
        return;
    }
    run.teleport_serial = item.place.teleport_serial;
    run.locomotion = LocomotionAdjustmentState::default();
    run.trajectory = TrajectoryState::default();
    let motion = &mut run.motion_matching;
    motion.playing = None;
    motion.history = RootHistory::default();
    motion.root_follow = None;
    motion.leftover_mps = Vec2::default();
    motion.travel_mps = Vec2::default();
    motion.way_off_rad = 0.0;
    motion.commitment = None;
    if let Some(spring) = &mut item.spring {
        spring.run.simulation.reset();
    }
}

fn advance_state(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some(animated) = &item.animated else {
        return;
    };
    let animator = &animated.animator;
    let playback_speed_scale = if animator.playing {
        animator.playback_speed_scale
    } else {
        0.0
    };
    item.playback_delta_sec = item.delta_sec.max(0.0) * playback_speed_scale;
    item.pose_playback_delta_sec = item.since_last_pose_sec.max(0.0) * playback_speed_scale;
    advance_clocks(item);
    let run = &mut *item.run;
    if !run.state_initialized {
        // A state's time runs from the first step that moves time on. Paused steps before it show the start of the
        // state.
        run.active_state = run.target_state;
        run.active_custom_state_name = run.target_custom_state_name;
        run.state_local_time_sec = 0.0;
        run.state_initialized = item.delta_sec > 0.0;
        run.full_body_montage_restarts = false;
    } else if run.target_state != run.active_state
        || run.target_custom_state_name != run.active_custom_state_name
        || run.full_body_montage_restarts
    {
        switch_to_target_state(item, scratch);
    } else {
        run.state_local_time_sec += item.playback_delta_sec;
        if let Some(landing) = &mut run.landing {
            landing.time_sec += item.playback_delta_sec;
        }
        let looping = item.graph().filter(|graph| graph.state.looping);
        if let Some(clip) = looping.and_then(|graph| graph.state_clip.clip()) {
            item.run.state_local_time_sec =
                precise_loop_time_sec(item.run.state_local_time_sec, clip.duration_sec);
        }
    }
    leave_landing_early(item);
    use_moving_state_clip(item);
    // A body moved by physics or by a timeline shows that pose alone: nothing of the walk before it blends in.
    if item.run.active_state == Posture::Ragdoll || item.external_drive {
        item.run.reset_grounded_motion();
    }
    update_steady_gait_blend(item, scratch);
    update_turn_around(item, scratch);
    item.animated_pose = item.run.active_state != Posture::Ragdoll;
}

/// The clip that plays at the animator's own time. A graph plays the clip of a standing character at it; its other
/// clips follow other clocks.
fn loop_of_current_time_sec(item: &WorkItem) -> Option<f32> {
    let clip = if let Some(played) = item.played_clip() {
        played.looping.then_some(&played.clip)
    } else {
        let samples = item.graph()?.samples();
        let standing = samples.iter().find(|sample| sample.is_standing());
        standing.map(|sample| &sample.clip)
    };
    Some(clip?.clip()?.duration_sec)
}

fn advance_clocks(item: &mut WorkItem) {
    let loop_sec = loop_of_current_time_sec(item);
    let run = &mut *item.run;
    item.previous_time_sec = run.current_time_sec;
    run.current_time_sec += item.playback_delta_sec;
    if let Some(loop_sec) = loop_sec {
        let precise_sec = precise_loop_time_sec(run.current_time_sec, loop_sec);
        item.previous_time_sec += precise_sec - run.current_time_sec;
        run.current_time_sec = precise_sec;
    }
    run.normalized_phase %= 1.0;
    if run.normalized_phase < 0.0 {
        run.normalized_phase += 1.0;
    }
}

fn switch_to_target_state(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let shown = item.last_base_pose().to_vec();
    let run = &mut *item.run;
    run.full_body_montage_restarts = false;
    run.frozen_transition_pose = shown;
    run.pending_inertialization = !item.mesh_run.local_poses.is_empty();
    let landed = run.active_state != Posture::Grounded && run.target_state == Posture::Grounded;
    if landed && run.state_moving_clip.is_some() {
        match_phase_to_shown_pose(item, scratch);
    }
    let contact_sec = item
        .graph()
        .and_then(|graph| graph.landing.as_ref())
        .filter(|landing| landed && landing.clip(None).is_loaded())
        .map(|landing| landing.settings.contact_sec);
    item.run.landing = contact_sec.map(|time_sec| Landing {
        time_sec,
        end_sec: f32::INFINITY,
        state: item.run.active_state_key(),
        moving_clip: item.run.state_moving_clip,
    });
    let start_sec = state_start_sec(item);
    let moving_clip = choose_moving_state_clip(item, start_sec, scratch);
    let run = &mut *item.run;
    run.state_moving_clip = moving_clip;
    run.active_state = run.target_state;
    run.active_custom_state_name = run.target_custom_state_name;
    run.state_local_time_sec = start_sec;
}

fn use_moving_state_clip(item: &mut WorkItem) {
    let Some(index) = item.run.state_moving_clip else {
        return;
    };
    let Some(graph) = item.graph_mut() else {
        return;
    };
    if let Some(moving) = graph.moving_clips.get(index) {
        graph.state_clip = moving.clip.clone();
        if let Some(air_clip) = &moving.air_clip {
            graph.air_clip = air_clip.clone();
        }
    }
}

/// The pose of the clips, with what an old pose leaves on it, the upper body layer and the rig of an MMD model.
fn pose_from_clips(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    keep_previous_base_pose(item);
    item.cache.last_active_clip_path.clear();
    match item.animated.as_ref().map(|animated| &animated.player) {
        Some(Player::Clip(_)) => sample_played_clip(item, scratch),
        Some(Player::Graph(_)) => {
            sample_graph_pose(item, scratch);
            blend_land_pose(item, scratch);
        }
        _ => write_bind_pose(&item.bound.skeleton, &mut item.mesh_run.local_poses),
    }
    if let Some(span) = item.root_motion.take() {
        hold_hips_over_root(item, scratch, &span.clip);
        show_pending_step(item, scratch);
    }

    blend_transition(item, scratch);
    item.run.base_poses.clone_from(&item.mesh_run.local_poses);
    offset_from_entity(item, scratch);
    apply_upper_body_layer(item, scratch);
    if !item.skeleton().mmd_rig.is_empty() {
        solve_own_rig(item, scratch);
    }
    let clip_moves_capsule =
        (item.motion_settings()).is_some_and(|settings| settings.clip_moves_capsule);
    let run = &mut *item.run;
    run.pose_output.uses_clip_contacts = run.turn_around.is_turning();
    run.pose_output.pose_jump_count =
        run.motion_matching.jump_count + run.motion_matching.source_switch_count;
    let motion = &run.motion_matching;
    run.pose_output.recorded_stride_scale = (motion.playing)
        .filter(|_| clip_moves_capsule)
        .map(|_| motion.gait_scale.travel / item.place.scale.y);
}

/// The two last poses tell how the shown character moves.
fn keep_previous_base_pose(item: &mut WorkItem) {
    if item.pose_playback_delta_sec <= 0.0 {
        return;
    }
    if !item.run.pending_inertialization {
        let mut previous = std::mem::take(&mut item.run.previous_base_poses);
        previous.clear();
        previous.extend_from_slice(item.last_base_pose());
        item.run.previous_base_poses = previous;
    }
    item.run.since_previous_base_pose_sec = item.pose_playback_delta_sec;
}

/// A character goes on as it stands until its next clip is loaded, instead of showing the bind pose.
pub(crate) fn hold_pose_while_loading(item: &mut WorkItem, clip: &ClipRef) -> bool {
    let joint_count = item.skeleton().joints.len();
    let holds = matches!(clip, ClipRef::Loading) && item.run.base_poses.len() == joint_count;
    if holds {
        item.mesh_run.local_poses.clone_from(&item.run.base_poses);
    }
    holds
}

fn sample_played_clip(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let time_sec = item.run.current_time_sec;
    let Some(played) = item.played_clip().cloned() else {
        return;
    };
    if hold_pose_while_loading(item, &played.clip) {
        return;
    }
    played.clip.sample(
        &item.bound.skeleton,
        time_sec,
        played.looping,
        &mut item.mesh_run.local_poses,
        &mut scratch.sampling,
    );
    let Some(clip) = played.clip.clip() else {
        return;
    };
    sample_morph_weights(clip, time_sec, played.looping, &mut item.cache.clip_morphs);
    item.cache
        .last_active_clip_path
        .clone_from(&clip.logical_path);
}

fn played_clip_span(item: &WorkItem) -> Option<RootMotionSpan> {
    let played = item.played_clip()?;
    (played.extract_root_motion && played.clip.is_loaded()).then(|| RootMotionSpan {
        clip: played.clip.clone(),
        previous_time_sec: item.previous_time_sec,
        time_sec: item.run.current_time_sec,
        looping: played.looping,
    })
}

/// A montage that played to its end hands over to the next state.
fn finish_full_body_montage(item: &mut WorkItem) {
    let Some(graph) = item.graph() else {
        return;
    };
    let run = &*item.run;
    let Some(montage) = run.full_body_montage else {
        return;
    };
    let plays_montage =
        run.active_state == Posture::CustomState && run.active_custom_state_name == Some(montage);
    if !plays_montage || graph.state.looping {
        return;
    }
    let duration_sec = graph.state_clip.duration_sec();
    // The last step goes its whole way, so that a character moved by the clip keeps its speed.
    let next_step_sec = run.state_local_time_sec + item.playback_delta_sec;
    let played_to_end = duration_sec > 1e-4 && next_step_sec > duration_sec;
    if !played_to_end && !matches!(graph.state_clip, ClipRef::Failed) {
        return;
    }
    let next = graph.state.on_finish_state;
    item.notifies.push(AnimationNotifyMessage {
        event_name: StringId::new(&format!("FullBodyFinished:{montage}")),
        normalized_phase: 1.0,
        locomotion_speed_mps: item.input.locomotion_speed_mps,
        ..AnimationNotifyMessage::default()
    });
    item.run.full_body_montage = next;
}

fn blend_transition(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    if item.held_by_tools
        && (item.run.motion_matching.jump_pending || item.run.pending_inertialization)
    {
        item.run.inertialization.active = false;
        item.run.previous_base_poses.clear();
        item.run.pending_inertialization = false;
        item.run.motion_matching.jump_pending = false;
    }
    if jumps_between_motions(item) && !item.run.pending_inertialization {
        begin_motion_jump_inertialization(item, scratch);
    }
    let delta_sec = item.pose_playback_delta_sec;
    let run = &mut *item.run;
    run.motion_matching.jump_pending = false;
    if run.pending_inertialization {
        run.inertialization.begin(PoseChange {
            shown: &run.frozen_transition_pose,
            previously_shown: &run.previous_base_poses,
            destination: &item.mesh_run.local_poses,
            previous_destination: &[],
            delta_sec,
            adds_last_fade: false,
        });
        run.previous_base_poses
            .clone_from(&run.frozen_transition_pose);
        run.pending_inertialization = false;
    }
    let half_life_sec = transition_half_life_sec(item);
    let joint_half_life_sec = &mut scratch.joint_half_life_sec;
    joint_half_life_sec.clear();
    let upper_body_half_life_sec = item
        .motion_settings()
        .map_or(0.0, |settings| settings.upper_body_pose_jump_half_life_sec);
    if let Some(animated) = &item.animated
        && item.run.inertialization.active
        && !item.run.turn_around.started_last_transition()
        && upper_body_half_life_sec > 0.0
    {
        let layer = animated.upper_layer.settings;
        upper_body_mask(
            &item.bound.skeleton,
            item.bound.avatar.as_deref(),
            layer.spine_feather_weight,
            layer.chest_feather_weight,
            joint_half_life_sec,
        );
        for value in &mut *joint_half_life_sec {
            *value = half_life_sec.lerp(upper_body_half_life_sec, *value);
        }
    }
    let blend = &mut item.run.inertialization;
    blend.step(joint_half_life_sec, half_life_sec, delta_sec);
    blend.apply(&mut item.mesh_run.local_poses);
}

fn transition_half_life_sec(item: &WorkItem) -> f32 {
    let of_animator = item
        .animated
        .as_ref()
        .map_or(0.0, |animated| animated.animator.transition_half_life_sec);
    let of_graph = item.graph().and_then(|graph| {
        if item.run.turn_around.started_last_transition() {
            Some(graph.graph.turn_around.blend_half_life_sec)
        } else {
            Some(graph.state.enter_half_life_sec).filter(|&enter_sec| enter_sec > 0.0)
        }
    });
    of_graph.unwrap_or(of_animator).max(0.0)
}

/// Shows the character beside the entity it follows.
fn offset_from_entity(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let (Some(offset), Some(hips)) = (item.root_offset, item.bound.joints.hips) else {
        return;
    };
    let skeleton = &item.bound.skeleton;
    let poses = &mut item.mesh_run.local_poses;
    compute_model_matrices(skeleton, poses, &mut scratch.model_matrices);
    let root = MotionRoot {
        position_m: Vec3::new(offset.offset_m.x, 0.0, offset.offset_m.y),
        yaw_rad: offset.yaw_offset_rad,
    };
    root.apply_to(skeleton, hips, &scratch.model_matrices, poses);
    lead_torso_toward_facing(item, offset.yaw_offset_rad, scratch);
}

fn lead_torso_toward_facing(item: &mut WorkItem, yaw_offset_rad: f32, scratch: &mut WorkerScratch) {
    let Some(settings) = item
        .motion_settings()
        .filter(|settings| settings.torso_lead_ratio > 0.0)
    else {
        return;
    };
    let joints = &item.bound.joints;
    let skeleton = &item.bound.skeleton;
    let chain = [joints.spine, joints.chest, joints.upper_chest].map(|joint| {
        let joint = joint?;
        Some((joint, skeleton.joints[joint as usize].parent?))
    });
    let count = chain.iter().flatten().count();
    if count == 0 {
        return;
    }
    let max_rad = settings.max_torso_lead_deg.to_radians();
    let total_rad = (-yaw_offset_rad * settings.torso_lead_ratio).clamp(-max_rad, max_rad);
    let twist = Quat::from_axis_angle(Vec3::Y, total_rad / count as f32);
    let poses = &mut item.mesh_run.local_poses;
    compute_model_matrices(skeleton, poses, &mut scratch.model_matrices);
    for (joint, parent) in chain.into_iter().flatten() {
        let parent_model = &scratch.model_matrices[parent as usize];
        let parent = extract_rotation(parent_model);
        let rotation = &mut poses[joint as usize].rotation;
        *rotation = (parent.inverse() * twist * parent * *rotation).normalize();
    }
}

/// The base pose decides how the rig of an MMD model moves: a clip of the model's own rig has keys that turn IK on and
/// off, and a clip of another rig already put the legs where they belong.
fn solve_own_rig(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let rig = &item.bound.skeleton.mmd_rig;
    let ik_enabled = &mut scratch.mmd_ik_enabled;
    ik_enabled.clear();
    ik_enabled.resize(rig.ik_chains.len(), true);
    let mut follow = |played: &ClipRef, time_sec: f32, looping: bool| {
        if let ClipRef::Own(clip) = played {
            sample_mmd_ik_enabled(
                rig,
                clip,
                clip_time_sec(clip, time_sec, looping),
                ik_enabled,
            );
        }
        played.retarget_rig().is_some()
    };
    let is_retargeted = if let Some(played) = item.played_clip() {
        follow(&played.clip, item.run.current_time_sec, played.looping)
    } else if let Some(graph) = item.graph() {
        if plays_state_clip(item) {
            let time_sec = item.run.state_local_time_sec;
            follow(&graph.state_clip, time_sec, graph.state.looping)
        } else {
            let samples = graph.samples().iter().map(|sample| &sample.clip);
            samples
                .chain(&graph.clips.motion)
                .any(|clip| clip.retarget_rig().is_some())
        }
    } else {
        false
    };
    let skipped_appends: &[u32] = if is_retargeted {
        ik_enabled.fill(false);
        &item.bound.appends_above_humanoid_bones
    } else {
        &[]
    };
    item.cache.mmd_stats = solve_mmd_rig(
        &item.bound.skeleton,
        ik_enabled,
        skipped_appends,
        &mut item.mesh_run.local_poses,
        &mut scratch.mmd,
    );
}

/// The bones that copy a turn, such as those that carry the leg mesh of an MMD model, copy it before the feet, the head
/// and the hands are adjusted; they do so again after it.
fn follow_adjusted_bones(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let bound = &item.bound;
    if bound.appends_after_adjustments.is_empty() {
        return;
    }
    let mesh_run = &mut *item.mesh_run;
    apply_appends_again(
        &bound.skeleton,
        &bound.appends_after_adjustments,
        &mut mesh_run.local_poses,
        &mut scratch.mmd,
    );
    compute_model_matrices(
        &bound.skeleton,
        &mesh_run.local_poses,
        &mut mesh_run.model_matrices,
    );
}

fn make_matrices_current(item: &mut WorkItem) {
    if item.hold_ragdoll_pose || item.matrices_current {
        return;
    }
    let skeleton = &item.bound.skeleton;
    let mesh_run = &mut *item.mesh_run;
    compute_model_matrices(
        skeleton,
        &mesh_run.local_poses,
        &mut mesh_run.model_matrices,
    );
    compute_skinning_matrices(
        skeleton,
        &mesh_run.model_matrices,
        mesh_run.skinning_matrices.edit(),
    );
    item.matrices_current = true;
}

fn swing_bones(item: &mut WorkItem) {
    let (Some(spring), Some(rig)) = (&mut item.spring, &item.cache.spring_rig) else {
        return;
    };
    let is_ragdoll = item.hold_ragdoll_pose
        || (item.animated.is_some() && item.run.active_state == Posture::Ragdoll);
    if is_ragdoll {
        spring.run.simulation.reset();
        return;
    }
    let scales = spring.component;
    let mesh_run = &mut *item.mesh_run;
    spring.run.simulation.step(
        &rig.rig,
        spring.tuning,
        &SpringBoneStep {
            delta_sec: item.since_last_pose_sec,
            tick_sec: spring.tick_sec,
            sim_time_sec: spring.sim_time_sec,
            entity_position: item.place.position,
            entity_rotation: item.place.rotation,
            entity_scale: item.place.scale.y,
            wind_scale: scales.wind_scale,
            headwind_strength: scales.headwind_strength,
            stiffness_scale: scales.stiffness_scale.max(0.0),
            gravity_scale: scales.gravity_scale,
            drag_scale: scales.drag_scale.max(0.0),
            anchor_inertia_scale: scales.anchor_inertia_scale.max(0.0),
        },
        &mut SwungPose {
            skeleton: &item.bound.skeleton,
            local_poses: &mesh_run.local_poses,
            model_matrices: &mut mesh_run.model_matrices,
            skinning_matrices: mesh_run.skinning_matrices.edit(),
        },
    );
}

/// The one place that catches a NaN or infinity of the animation. What the entity carries to the next tick may hold it
/// too, so its animation starts over.
fn replace_broken_pose(item: &mut WorkItem) {
    let is_broken = |matrix: &Mat4| !matrix.is_finite();
    let skeleton = &item.bound.skeleton;
    let mesh_run = &mut *item.mesh_run;
    let Some(broken) = mesh_run.model_matrices.iter().position(is_broken) else {
        return;
    };
    if !std::mem::replace(&mut item.cache.reported_broken_pose, true) {
        log::error!(
            "Entity {} shows the rest pose: joint '{}' of '{}' got a pose that is not finite",
            item.entity.index,
            skeleton.joints[broken].name,
            skeleton.logical_path
        );
    }
    let animator = item.animated.as_ref().map(|animated| &animated.animator);
    *item.run = AnimatorRuntime::starting_at(animator);
    if let Some(spring) = &mut item.spring {
        spring.run.simulation.reset();
    }
    write_bind_pose(skeleton, &mut mesh_run.local_poses);
    item.hold_ragdoll_pose = false;
    item.matrices_current = false;
    make_matrices_current(item);
}

fn show_morphs(item: &mut WorkItem) {
    let shown = &mut item.mesh_run.morph_weights;
    for morph in &item.cache.clip_morphs {
        accumulate_morph_weight(
            shown,
            &morph.mesh_path,
            &morph.name,
            morph.index,
            morph.weight,
        );
    }
    let Some(expression) = item.expression else {
        return;
    };
    let blink_weight = expression.blink_weight.max(step_auto_blink(item));
    for (preset, name, weight) in [
        (ExpressionPreset::Happy, "Happy", expression.happy_weight),
        (ExpressionPreset::Angry, "Angry", expression.angry_weight),
        (ExpressionPreset::Sad, "Sad", expression.sad_weight),
        (
            ExpressionPreset::Relaxed,
            "Relaxed",
            expression.relaxed_weight,
        ),
        (
            ExpressionPreset::Surprised,
            "Surprised",
            expression.surprised_weight,
        ),
        (ExpressionPreset::Blink, "Blink", blink_weight),
        (ExpressionPreset::Aa, "Aa", expression.aa_weight),
        (ExpressionPreset::Ih, "Ih", expression.ih_weight),
        (ExpressionPreset::Ou, "Ou", expression.ou_weight),
        (ExpressionPreset::Ee, "Ee", expression.ee_weight),
        (ExpressionPreset::Oh, "Oh", expression.oh_weight),
    ] {
        show_expression(item, preset, name, weight);
    }
}

/// The weight of the blink that runs by itself, 0 between blinks.
fn step_auto_blink(item: &mut WorkItem) -> f32 {
    let Some(expression) = item
        .expression
        .filter(|expression| expression.auto_blink_enabled && !item.external_drive)
    else {
        return 0.0;
    };
    let interval_sec = expression.blink_interval_sec;
    let duration_sec = expression
        .blink_duration_sec
        .min(interval_sec * 0.5)
        .max(0.04);
    let is_playing = item
        .animated
        .as_ref()
        .is_none_or(|animated| animated.animator.playing);
    let timer_sec = &mut item.run.blink_timer_sec;
    if is_playing && item.since_last_pose_sec > 0.0 {
        *timer_sec = (*timer_sec + item.since_last_pose_sec) % interval_sec;
    }
    if *timer_sec < duration_sec {
        (*timer_sec / duration_sec * std::f32::consts::PI).sin()
    } else {
        0.0
    }
}

/// An avatar without this preset uses the morph target of the same name on every mesh.
fn show_expression(item: &mut WorkItem, preset: ExpressionPreset, name: &str, weight: f32) {
    if weight <= 1e-4 {
        return;
    }
    let weight = weight.min(1.0);
    let morphs = &mut item.mesh_run.morph_weights;
    let avatar = item.bound.avatar.as_deref();
    let Some(binding) = avatar
        .and_then(|avatar| avatar.expression(preset))
        .filter(|binding| !binding.morph_binds.is_empty())
    else {
        accumulate_morph_weight(morphs, "", name, None, weight);
        return;
    };
    let weight = match (binding.is_binary, weight < 0.5) {
        (true, true) => return,
        (true, false) => 1.0,
        (false, _) => weight,
    };
    for bind in &binding.morph_binds {
        accumulate_morph_weight(
            morphs,
            &bind.mesh_path,
            &bind.morph_name,
            bind.morph_index,
            weight * bind.weight_scale,
        );
    }
}
