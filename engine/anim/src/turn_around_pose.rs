//! Plays the clip of a sharp turn while the entity turns under it.

use std::mem::take;

use plana_core::math::{FloatExt, wrap_signed_rad, yaw_rad_of_xz};

use crate::clips::ClipRef;
use crate::components::Posture;
use crate::evaluation::WorkItem;
use crate::graph::AnimationGraph;
use crate::locomotion_pose::{
    CLIP_PROBE_STEP_SEC, asks_to_move, hips_and_feet, knows_shown_motion,
    match_phase_to_shown_pose, measure_foot_pose, shown_foot_pose, start_transition,
};
use crate::motion::MotionRoot;
use crate::pose::{JointTransform, bind_model_rotation, compute_model_matrices};
use crate::scratch::WorkerScratch;
use crate::turn_around::{Turn, TurnAroundDescription, TurnAroundState, continuous_turn_rad};

/// What a character needs to turn around.
#[derive(Clone, Copy)]
struct Turning<'a> {
    graph: &'a AnimationGraph,
    clips: &'a [ClipRef],
    /// Hips, left foot, right foot.
    joints: [u32; 3],
}

impl<'a> Turning<'a> {
    fn of(item: &WorkItem<'a>) -> Option<Self> {
        let played = item.graph()?;
        let (graph, clips) = (played.graph, played.clips.turn_around.as_slice());
        let turn = item.run.turn_around.turn();
        let is_free = played.motion_database().is_none()
            && item.run.active_state == Posture::Grounded
            && turn.map_or(0, |turn| turn.clip) < clips.len();
        Some(Self {
            graph,
            clips,
            joints: hips_and_feet(item).filter(|_| is_free)?,
        })
    }

    fn settings(&self) -> &'a TurnAroundDescription {
        &self.graph.turn_around
    }

    /// The pose of a clip with the body on the origin, facing `facing_yaw_rad`. Returns the yaw it had in the clip.
    fn sample(
        &self,
        item: &WorkItem,
        clip: usize,
        time_sec: f32,
        facing_yaw_rad: f32,
        pose: &mut Vec<JointTransform>,
        scratch: &mut WorkerScratch,
    ) -> f32 {
        let skeleton = item.skeleton();
        let hips = self.joints[0];
        self.clips[clip].sample(skeleton, time_sec, false, pose, &mut scratch.sampling);
        compute_model_matrices(skeleton, pose, &mut scratch.model_matrices);
        let hips_model = &scratch.model_matrices[hips as usize];
        let root = MotionRoot::of_hips(hips_model, bind_model_rotation(skeleton, hips));
        MotionRoot {
            yaw_rad: root.yaw_rad - facing_yaw_rad,
            ..root
        }
        .remove_from(skeleton, hips, &scratch.model_matrices, pose);
        root.yaw_rad
    }

    fn yaw_rad_at(
        &self,
        item: &WorkItem,
        clip: usize,
        time_sec: f32,
        scratch: &mut WorkerScratch,
    ) -> f32 {
        let mut pose = take(&mut scratch.pose_a);
        let yaw_rad = self.sample(item, clip, time_sec, 0.0, &mut pose, scratch);
        scratch.pose_a = pose;
        yaw_rad
    }

    fn is_wanted(&self, item: &WorkItem) -> bool {
        let settings = self.settings();
        let input = item.input;
        let moves_against_intent =
            input.local_move_velocity_xz_mps.dot(input.local_move_input) < 0.0;
        !input.crouching
            && turns_into_its_way(item)
            && moves_against_intent
            && input.locomotion_speed_mps >= settings.min_speed_mps
            && yaw_rad_of_xz(input.local_move_input).abs() >= settings.min_angle_deg.0.to_radians()
    }

    fn is_over(&self, item: &WorkItem, turn: &Turn) -> bool {
        let settings = self.settings();
        let wanted_yaw_rad = item.place.yaw_rad() + yaw_rad_of_xz(item.input.local_move_input);
        let error_rad = wrap_signed_rad(wanted_yaw_rad - turn.start_yaw_rad - turn.turn_yaw_rad);
        !turns_into_its_way(item)
            || error_rad.abs() > settings.cancel_angle_deg.0.to_radians()
            || turn.elapsed_sec >= settings.duration_sec
    }

    /// Enters the clip that turns to the same side where its feet are nearest to those shown.
    fn start(&self, item: &WorkItem, scratch: &mut WorkerScratch) -> Option<Turn> {
        const ENTRY_STEP_SEC: f32 = 1.0 / 30.0;
        let settings = self.settings();
        let turn_yaw_rad = yaw_rad_of_xz(item.input.local_move_input);
        let shown = shown_foot_pose(item, self.joints, scratch);
        let runs = !settings.run_clips.is_empty()
            && item.input.locomotion_speed_mps >= settings.run_speed_mps;
        let clips = if runs {
            settings.clips.len()..self.clips.len()
        } else {
            0..settings.clips.len()
        };
        let mut pose = take(&mut scratch.pose_a);
        let mut previous_pose = take(&mut scratch.pose_b);
        let mut nearest = None;
        let mut nearest_m = f32::INFINITY;
        for clip in clips {
            let clip_sec = self.clips[clip].duration_sec();
            let start_yaw_rad = self.sample(item, clip, 0.0, 0.0, &mut pose, scratch);
            let middle_yaw_rad = self.sample(item, clip, clip_sec * 0.5, 0.0, &mut pose, scratch);
            let turned_rad = wrap_signed_rad(middle_yaw_rad - start_yaw_rad);
            if turned_rad * sign(turn_yaw_rad) <= 0.0 {
                continue;
            }
            let window_sec = settings.entry_window_sec.min(clip_sec * 0.4);
            for step in 1..(window_sec / ENTRY_STEP_SEC) as u32 {
                let time_sec = step as f32 * ENTRY_STEP_SEC;
                self.sample(item, clip, time_sec, 0.0, &mut pose, scratch);
                let before_sec = time_sec - ENTRY_STEP_SEC;
                self.sample(item, clip, before_sec, 0.0, &mut previous_pose, scratch);
                let entry = measure_foot_pose(
                    item,
                    self.joints,
                    [&previous_pose, &pose],
                    ENTRY_STEP_SEC,
                    &mut scratch.model_matrices,
                );
                let distance_m = shown.distance_m(&entry);
                if distance_m < nearest_m {
                    nearest_m = distance_m;
                    nearest = Some((clip, time_sec));
                }
            }
        }
        scratch.pose_a = pose;
        scratch.pose_b = previous_pose;
        nearest.map(|(clip, clip_start_sec)| Turn {
            clip,
            clip_start_sec,
            elapsed_sec: 0.0,
            start_yaw_rad: item.place.yaw_rad(),
            turn_yaw_rad,
        })
    }

    /// Which feet stand on the ground in the clip.
    fn contacts(
        &self,
        item: &WorkItem,
        clip: usize,
        time_sec: f32,
        scratch: &mut WorkerScratch,
    ) -> [bool; 2] {
        let settings = self.settings();
        let skeleton = item.skeleton();
        let legs = &item.bound.joints.legs;
        let [_, left_foot, right_foot] = self.joints;
        let balls = [
            legs[0].toes.unwrap_or(left_foot),
            legs[1].toes.unwrap_or(right_foot),
        ];
        let WorkerScratch {
            pose_a,
            model_matrices,
            sampling,
            ..
        } = scratch;
        let mut balls_at = |time_sec: f32| {
            self.clips[clip].sample(skeleton, time_sec, false, pose_a, sampling);
            compute_model_matrices(skeleton, pose_a, model_matrices);
            balls.map(|ball| model_matrices[ball as usize].w_axis.truncate())
        };
        let before = balls_at((time_sec - CLIP_PROBE_STEP_SEC).max(0.0));
        let now = balls_at(time_sec);
        [0, 1].map(|foot| {
            let moved = now[foot] - before[foot];
            now[foot].y <= settings.contact_height_m
                && moved.x.hypot(moved.z) <= settings.contact_speed_mps * CLIP_PROBE_STEP_SEC
        })
    }
}

fn turns_into_its_way(item: &WorkItem) -> bool {
    asks_to_move(item) && item.input.local_facing_yaw_rad.is_none()
}

fn sign(turn_rad: f32) -> f32 {
    if turn_rad >= 0.0 { 1.0 } else { -1.0 }
}

pub fn update_turn_around(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let can_turn = !item.run.pending_inertialization && knows_shown_motion(item);
    let Some(turning) = Turning::of(item).filter(|_| can_turn) else {
        item.run.turn_around = TurnAroundState::default();
        return;
    };
    let delta_sec = item.playback_delta_sec;
    if delta_sec <= 0.0 {
        return;
    }
    match &mut item.run.turn_around {
        TurnAroundState::None => {}
        TurnAroundState::Turning(turn) => turn.elapsed_sec += delta_sec,
        TurnAroundState::Ended { since_sec } => *since_sec += delta_sec,
    }
    let mut pose_jumps = false;
    let turn = item.run.turn_around.turn();
    if turn.is_some_and(|turn| turning.is_over(item, turn)) {
        item.run.turn_around = TurnAroundState::Ended { since_sec: 0.0 };
        match_phase_to_shown_pose(item, scratch);
        pose_jumps = true;
    }
    if !item.run.turn_around.is_turning()
        && turning.is_wanted(item)
        && let Some(turn) = turning.start(item, scratch)
    {
        item.run.turn_around = TurnAroundState::Turning(turn);
        pose_jumps = true;
    }
    if pose_jumps {
        start_transition(item);
    }
}

pub(crate) fn apply_turn_around_pose(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let Some(turning) = Turning::of(item) else {
        return;
    };
    let settings = turning.settings();
    let turn = match item.run.turn_around {
        TurnAroundState::None => return,
        TurnAroundState::Turning(turn) => turn,
        TurnAroundState::Ended { since_sec } => {
            let returned = since_sec.smoothstep(0.0, settings.stride_return_sec);
            let speed_mps = &mut item.run.pose_output.clip_speed_mps;
            *speed_mps = item.input.locomotion_speed_mps.lerp(*speed_mps, returned);
            return;
        }
    };
    let clip = turn.clip;
    let end_sec = turning.clips[clip].duration_sec();
    let played = (turn.elapsed_sec / settings.duration_sec).clamp(0.0, 1.0);
    let time_sec = turn.clip_start_sec + (end_sec - turn.clip_start_sec) * played;
    let sign = sign(turn.turn_yaw_rad);
    let [start_yaw_rad, end_yaw_rad, now_yaw_rad] = [turn.clip_start_sec, end_sec, time_sec]
        .map(|time_sec| turning.yaw_rad_at(item, clip, time_sec, scratch));
    let clip_turn_rad = continuous_turn_rad(end_yaw_rad, start_yaw_rad, sign);
    let turned_rad = continuous_turn_rad(now_yaw_rad, start_yaw_rad, sign);
    let progress = turned_rad / (sign * (sign * clip_turn_rad).max(0.5));
    let facing_yaw_rad = turn.start_yaw_rad + turn.turn_yaw_rad * progress - item.place.yaw_rad();
    let mut pose = take(&mut item.mesh_run.local_poses);
    turning.sample(item, clip, time_sec, facing_yaw_rad, &mut pose, scratch);
    item.mesh_run.local_poses = pose;
    let clip_contacts = turning.contacts(item, clip, time_sec, scratch);
    let shown = &mut item.run.pose_output;
    shown.clip_contacts = clip_contacts;
    shown.clip_speed_mps = 0.0;
}
