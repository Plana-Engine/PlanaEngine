//! Plays the clips of a motion database: finds the frame that fits the pose and the way to go, and lets the shown
//! character walk as its clip does, with the capsule close by.

use std::mem::take;

use plana_core::math::{
    DVec2, FloatExt, Quat, Vec2, Vec3, WorldPosition, wrap_signed_rad, yaw_forward_xz,
    yaw_rad_of_xz,
};

use crate::clips::ClipRef;
use crate::components::{AnimationNotifyMessage, LocomotionInputRuntime, Posture};
use crate::evaluation::{EntityPlace, WorkItem};
use crate::graph::{AnimationGraph, Foot, MotionMatchingDescription};
use crate::inertialization::{PoseChange, share_left};
use crate::locomotion_pose::{
    feature_joints, hips_and_feet, land_clip_starts_to_fade, start_transition, step_pose_back,
};
use crate::motion::{
    ClipMoment, Commitment, Features, GaitQuery, GaitScale, Goal, LastSearch, MotionDatabase,
    MotionMatchingState, MotionRoot, PreviousMotion, RootFollow, RootHistory, SearchExclusion,
    ShownPose, SituationState, TRAJECTORY_TIMES_SEC, Trajectory, WorldGoal,
};
use crate::pose::{JointTransform, bind_pose, compute_model_matrices};
use crate::sampling::write_bind_pose;
use crate::scratch::WorkerScratch;

/// The motion matching of a character that stands on the ground.
#[derive(Clone, Copy)]
pub(crate) struct Matching<'a> {
    pub settings: &'a MotionMatchingDescription,
    pub database: &'a MotionDatabase,
    clips: &'a [ClipRef],
    graph: &'a AnimationGraph,
}

impl<'a> Matching<'a> {
    /// None for a graph without motion matching, before its clips are loaded, and off the ground.
    pub fn of(item: &WorkItem<'a>) -> Option<Self> {
        let played = item.graph()?;
        let database = played.motion_database().filter(|motion| !motion.is_empty());
        (item.run.active_state == Posture::Grounded).then_some(Self {
            settings: played.motion_settings()?,
            database: database?,
            clips: &played.clips.motion,
            graph: played.graph,
        })
    }

    /// The pose of a clip, standing at the origin and facing forward. Leaves the model matrices of the pose with the
    /// root of the clip still in it.
    fn sample(
        &self,
        item: &WorkItem,
        at: ClipMoment,
        pose: &mut Vec<JointTransform>,
        scratch: &mut WorkerScratch,
    ) {
        let skeleton = item.skeleton();
        let WorkerScratch {
            model_matrices,
            sampling,
            ..
        } = scratch;
        self.clips[at.clip].sample(skeleton, at.time_sec, false, pose, sampling);
        let Some(hips) = item.bound.joints.hips else {
            return;
        };
        compute_model_matrices(skeleton, pose, model_matrices);
        let root = self.database.root_at(at.clip, at.time_sec);
        root.remove_from(skeleton, hips, model_matrices, pose);
    }

    /// Where the root is at the start and at the end of the part of the clip that one tick plays.
    fn step_of(&self, at: ClipMoment, clip_delta_sec: f32) -> [MotionRoot; 2] {
        step_ending_at(at.time_sec, clip_delta_sec)
            .map(|time_sec| self.database.root_at(at.clip, time_sec))
    }
}

/// The part of the clip that one tick plays. At the very start of a clip it is the tick after.
fn step_ending_at(clip_time_sec: f32, step_sec: f32) -> [f32; 2] {
    let from_sec = (clip_time_sec - step_sec).max(0.0);
    [from_sec, from_sec + step_sec]
}

fn ground_of(position: WorldPosition) -> DVec2 {
    DVec2::new(position.x, position.z)
}

fn to_f64(ground: Vec2) -> DVec2 {
    DVec2::new(f64::from(ground.x), f64::from(ground.y))
}

fn rotated_on_ground(rotation: Quat, ground: Vec2) -> Vec2 {
    let rotated = rotation * Vec3::new(ground.x, 0.0, ground.y);
    Vec2::new(rotated.x, rotated.z)
}

/// How far a clip goes from one root to the next, for a character shown at this yaw.
fn clip_travel(from: MotionRoot, to: MotionRoot, shown_yaw_rad: f32, travel_scale: f32) -> Vec2 {
    let turn = Quat::from_axis_angle(Vec3::Y, shown_yaw_rad - from.yaw_rad);
    let travel = turn * (to.position_m - from.position_m) * travel_scale;
    Vec2::new(travel.x, travel.z)
}

pub fn predict_trajectory(item: &mut WorkItem) {
    let matching = Matching::of(item).filter(|_| item.animated_pose);
    item.run.trajectory.predicted = matching.is_some();
    if let Some(matching) = matching {
        update_gait_scale(item, &matching);
        item.run.trajectory.path = predict_entity_trajectory(item, matching.settings);
    }
}

/// Fits the recorded walk or run, whichever is nearer, to the speed that the game asks for.
fn update_gait_scale(item: &mut WorkItem, matching: &Matching) {
    const STANDING_SPEED_MPS: f32 = 0.2;
    const HALF_LIFE_SEC: f32 = 0.1;
    // The other half evens out the speed within a stride.
    const SHARE_WITHOUT_SCALE: f32 = 0.5;
    let size = item.place.scale.y;
    let asked_mps = motion_goal(item.input).speed_mps;
    let motion = &mut item.run.motion_matching;
    if asked_mps > 0.0 {
        motion.gait_scale_goal = GaitScale::for_speed(
            asked_mps,
            size,
            &matching.database.steady_speeds_mps,
            matching.settings.max_speed_change_ratio * SHARE_WITHOUT_SCALE,
        );
    } else if item.input.local_move_velocity_xz_mps.length() < STANDING_SPEED_MPS {
        motion.gait_scale_goal = GaitScale::of_size(size);
    }
    let left = share_left(item.delta_sec, HALF_LIFE_SEC);
    motion.gait_scale = motion.gait_scale_goal.lerp(motion.gait_scale, left);
}

/// In the time and the size of the recorded clips.
fn predict_entity_trajectory(
    item: &mut WorkItem,
    settings: &MotionMatchingDescription,
) -> Trajectory {
    let gait = item.run.motion_matching.gait_scale;
    let clip_speed_goal = item.run.motion_matching.gait_scale_goal.speed();
    let delta_sec = item.delta_sec * gait.playback;
    let input = item.input;
    let velocity_mps = input.local_move_velocity_xz_mps / gait.speed();
    let yaw_rad = item.place.yaw_rad();
    let motion = &mut item.run.trajectory;
    let mut acceleration_mps2 = Vec2::ZERO;
    if let Some(previous) = motion.previous.filter(|_| delta_sec > 1e-5) {
        acceleration_mps2 = (velocity_mps - previous.velocity_mps) / delta_sec;
        let measured_rate = wrap_signed_rad(yaw_rad - previous.yaw_rad) / delta_sec;
        motion.yaw_rate_rad_per_sec +=
            (measured_rate - motion.yaw_rate_rad_per_sec) * (delta_sec * 20.0).min(1.0);
    }
    if delta_sec > 0.0 || motion.previous.is_none() {
        motion.previous = Some(PreviousMotion {
            velocity_mps,
            yaw_rad,
        });
    }
    let limits = &input.local_move_limits;
    let intent = input.local_move_input;
    if settings.predict_from_intent && limits.acceleration_mps2 > 0.0 {
        return Trajectory::on_ground(
            velocity_mps,
            intent,
            input.local_facing_yaw_rad,
            input.asked_speed_mps / clip_speed_goal,
            &limits.scaled(gait.playback, gait.travel),
        );
    }
    let ahead_mps = velocity_mps + acceleration_mps2 * settings.acceleration_lookahead_sec;
    let goal_mps = if !settings.predict_from_intent {
        ahead_mps
    } else if intent.length() > 0.1 {
        intent / intent.length() * velocity_mps.length().max(ahead_mps.length())
    } else {
        Vec2::ZERO
    };
    Trajectory::from_velocity(
        velocity_mps,
        goal_mps,
        settings.velocity_half_life_sec,
        motion.yaw_rate_rad_per_sec,
        settings.turn_half_life_sec,
    )
}

pub fn motion_goal(input: &LocomotionInputRuntime) -> Goal {
    let moves = input.local_move_input.length() > 0.1;
    let travel_rad = if moves {
        yaw_rad_of_xz(input.local_move_input)
    } else {
        0.0
    };
    let speed_mps = if moves { input.asked_speed_mps } else { 0.0 };
    match input.local_facing_yaw_rad {
        Some(facing) => Goal {
            turn_rad: facing.0,
            travel_rad: Some(travel_rad),
            speed_mps,
        },
        None => Goal {
            turn_rad: travel_rad,
            travel_rad: None,
            speed_mps,
        },
    }
}

fn to_world_goal(place: &EntityPlace, goal: &Goal) -> WorldGoal {
    let entity_yaw_rad = place.yaw_rad();
    WorldGoal {
        yaw_rad: entity_yaw_rad + goal.turn_rad,
        travel_yaw_rad: goal
            .travel_rad
            .map(|travel_rad| entity_yaw_rad + travel_rad),
        speed_mps: goal.speed_mps,
    }
}

fn starts_stops_or_turns(from: &WorldGoal, to: &WorldGoal, turn_rad: f32) -> bool {
    let moves = from.speed_mps > 0.0;
    if moves != (to.speed_mps > 0.0) || from.travel_yaw_rad.is_some() != to.travel_yaw_rad.is_some()
    {
        return true;
    }
    let turns = |from_rad: f32, to_rad: f32| wrap_signed_rad(from_rad - to_rad).abs() >= turn_rad;
    match from.travel_yaw_rad.zip(to.travel_yaw_rad) {
        Some((from_travel, to_travel)) => {
            turns(from.yaw_rad, to.yaw_rad) || (moves && turns(from_travel, to_travel))
        }
        None => moves && turns(from.yaw_rad, to.yaw_rad),
    }
}

/// The playing clip was chosen for the goal that the player still asks for.
fn keeps_goal(chosen: Option<&Commitment>, goal: &WorldGoal) -> bool {
    const OTHER_TURN_RAD: f32 = 0.35;
    const SAME_SPEED_MPS: f32 = 0.2;
    chosen.is_some_and(|chosen| {
        (chosen.goal.speed_mps - goal.speed_mps).abs() < SAME_SPEED_MPS
            && !starts_stops_or_turns(&chosen.goal, goal, OTHER_TURN_RAD)
    })
}

/// Going on with the playing clip until the next search would drag a foot or turn the body before the feet.
fn needs_new_motion_at_once(searched: Option<&WorldGoal>, goal: &WorldGoal) -> bool {
    const TURNS_BACK_RAD: f32 = 2.617_994;
    searched.is_some_and(|searched| starts_stops_or_turns(searched, goal, TURNS_BACK_RAD))
}

/// What the clip shows of the frames of the database.
#[derive(Clone, Copy, Default)]
struct Playing {
    clip: Option<ClipMoment>,
    /// None without a database frame at the clip's time.
    frame: Option<usize>,
    /// The clip's time is past its last frame.
    ended: bool,
}

impl Playing {
    /// The frame to go on with.
    fn next_frame(&self) -> Option<usize> {
        self.frame.filter(|_| !self.ended)
    }

    fn advance(
        motion: &mut MotionMatchingState,
        database: &MotionDatabase,
        playback_delta_sec: f32,
    ) -> Self {
        let clip_count = database.roots.len();
        let clip_delta_sec = playback_delta_sec * motion.playback();
        let playing = motion.playing.as_mut();
        let Some(at) = playing.filter(|at| at.clip < clip_count) else {
            return Self::default();
        };
        at.time_sec += clip_delta_sec;
        motion.since_search_sec += playback_delta_sec;
        let frame = database.frame_at(at.clip, at.time_sec);
        Self {
            clip: Some(*at),
            frame,
            ended: frame.is_some_and(|frame| {
                at.time_sec > database.frames[frame].time_sec + 1.0 / database.sample_rate_hz
            }),
        }
    }
}

/// Goes on with the playing clip or jumps to one that fits better.
pub fn advance_motion_matching(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let is_matching = item.animated_pose && !item.run.motion_matching.plays_blend_space;
    let Some(matching) = Matching::of(item).filter(|_| is_matching) else {
        return;
    };
    let settings = matching.settings;
    let mut trajectory = item.run.trajectory.path;
    trajectory_from_shown_root(item, settings, &mut trajectory);
    let is_fresh_start = land_clip_starts_to_fade(item);
    let mut goal = motion_goal(item.input);
    let world_goal = to_world_goal(&item.place, &goal);
    let motion = &mut item.run.motion_matching;
    goal.speed_mps /= motion.gait_scale_goal.speed();
    let velocity_mps = item.input.local_move_velocity_xz_mps / motion.gait_scale.speed();
    let wall_ahead_m = (item.input.wall_ahead_m).map(|wall_m| wall_m / motion.gait_scale.travel);
    motion.situation = motion.situation.next(velocity_mps, &goal, wall_ahead_m);
    motion.jump_pending = false;
    if settings.weights.past_trajectory_weight > 0.0 {
        trajectory.past = motion.history.past(motion.gait_scale.travel);
    }
    let playing = if is_fresh_start {
        Playing::default()
    } else {
        Playing::advance(motion, matching.database, item.playback_delta_sec)
    };
    let chosen = motion.commitment.as_ref();
    let is_on_the_way = keeps_goal(chosen, &world_goal)
        && playing
            .clip
            .zip(chosen)
            .is_some_and(|(at, chosen)| at.time_sec < chosen.arrive_at_clip_sec);
    let is_search_due = !is_on_the_way
        && (playing.next_frame().is_none()
            || needs_new_motion_at_once(motion.last_searched_goal.as_ref(), &world_goal)
            || motion.since_search_sec >= settings.search_interval_sec);
    let frame = if is_search_due {
        let shown = if playing.frame.is_none() {
            shown_motion_pose(item, scratch)
        } else {
            None
        };
        let search = Search {
            matching,
            trajectory,
            goal,
            world_goal,
            situation: item.run.motion_matching.situation,
            playing,
            shown,
        };
        search.jump_to_better_frame(&mut item.run.motion_matching)
    } else {
        playing.frame
    };
    item.run.motion_matching.current_frame = frame;
}

/// Sees the way to go from the shown character, which may be off its capsule.
fn trajectory_from_shown_root(
    item: &WorkItem,
    settings: &MotionMatchingDescription,
    trajectory: &mut Trajectory,
) {
    let Some(root) = item.run.motion_matching.root_follow else {
        return;
    };
    if settings.root_follow_half_life_sec <= 0.0 {
        return;
    }
    let future = &mut trajectory.future;
    let moving =
        (future.positions_m[2].length() / settings.resting_travel_m.max(1e-3)).clamp(0.0, 1.0);
    let to_clip = moving / item.run.motion_matching.gait_scale.travel;
    let offset = rotated_on_ground(item.place.rotation.inverse(), root.offset_m) * to_clip;
    let undo_yaw = Quat::from_axis_angle(Vec3::Y, -root.yaw_offset_rad * moving);
    for position_m in &mut future.positions_m {
        *position_m = rotated_on_ground(undo_yaw, *position_m - offset);
    }
    for direction in &mut future.directions {
        *direction = rotated_on_ground(undo_yaw, *direction);
    }
}

fn shown_motion_pose(item: &WorkItem, scratch: &mut WorkerScratch) -> Option<ShownPose> {
    const STILL_SEC: f32 = 1.0 / 60.0;
    let joints = hips_and_feet(item)?;
    let gait = item.run.motion_matching.gait_scale;
    let mut delta_sec = item.run.since_previous_base_pose_sec * gait.playback;
    let mut pose = item.last_base_pose();
    let mut previous_pose = &item.run.previous_base_poses[..];
    // A character that shows nothing yet stands in its bind pose. Without a pose the search takes the average of all
    // clips, which moves, and the character would stand as if it had just stopped.
    let bind;
    if pose.is_empty() {
        bind = bind_pose(&item.bound.skeleton);
        pose = &bind;
    }
    if previous_pose.len() != pose.len() || delta_sec <= 0.0 {
        previous_pose = pose;
        delta_sec = STILL_SEC;
    }
    let mut measure = |pose| feature_joints(item, joints, pose, &mut scratch.model_matrices);
    let previous = measure(previous_pose);
    let now = measure(pose);
    let velocity_mps = item.input.local_move_velocity_xz_mps / gait.speed();
    let travel_m = Vec3::new(velocity_mps.x, 0.0, velocity_mps.y) * delta_sec;
    let [previous_hips_m, previous_left_m, previous_right_m] =
        previous.map(|joint| joint.w_axis.truncate() - travel_m);
    Some(ShownPose {
        hips_model: now[0],
        facing_yaw_rad: item.input.local_facing_yaw_rad.map(|_| 0.0),
        feet_m: [now[1].w_axis.truncate(), now[2].w_axis.truncate()],
        previous_hips_m,
        previous_feet_m: [previous_left_m, previous_right_m],
        delta_sec,
    })
}

struct Search<'a> {
    matching: Matching<'a>,
    trajectory: Trajectory,
    goal: Goal,
    world_goal: WorldGoal,
    situation: SituationState,
    playing: Playing,
    /// The pose to start from when no frame of the database plays.
    shown: Option<ShownPose>,
}

struct Found {
    query: Features,
    frame: Option<usize>,
    cost: f32,
}

/// What a search for this goal wants besides the pose and the way.
pub(crate) fn wanted_gait<'a>(
    settings: &'a MotionMatchingDescription,
    trajectory: &Trajectory,
    goal: &Goal,
    state: &SituationState,
) -> GaitQuery<'a> {
    /// The body goes on at its speed for about this long before it has that of the clip.
    const TAKEOVER_SEC: f32 = 0.05;
    const STANDING_WAY_M: f32 = 0.1;
    let mut gait = GaitQuery {
        min_remaining_sec: settings.min_remaining_sec,
        max_way_left_m: (state.wall_ahead_m)
            .map(|wall_m| (wall_m - state.speed_mps * TAKEOVER_SEC).max(STANDING_WAY_M)),
        clips: &settings.clips,
        situation: state.situation,
        aims: goal.travel_rad.is_some() && settings.has_aim_clips(),
        ..GaitQuery::default()
    };
    if settings.arrival.miss_goal_cost > 0.0 {
        gait.goal = Some(*goal);
        gait.arrival = settings.arrival;
    }
    if settings.gait_mismatch_cost > 0.0 {
        gait.running = Some(trajectory.end_speed_mps() > settings.run_speed_mps);
        gait.mismatch_cost = settings.gait_mismatch_cost;
        gait.run_speed_mps = if settings.gait_from_speed {
            settings.run_speed_mps
        } else {
            0.0
        };
        gait.flight_also_runs = settings.gait_flight_also_runs;
    }
    if settings.activity_mismatch_cost > 0.0 {
        gait.activity = trajectory.wanted_activity(&settings.activities);
        gait.activity_mismatch_cost = settings.activity_mismatch_cost;
    }
    gait
}

impl Search<'_> {
    fn exclusion(&self) -> Option<SearchExclusion> {
        const IGNORE_NEAR_PLAYING_SEC: f32 = 0.2;
        self.playing.clip.map(|playing| SearchExclusion {
            clip: playing.clip,
            time_sec: playing.time_sec,
            window_sec: IGNORE_NEAR_PLAYING_SEC,
        })
    }

    fn along(&self, trajectory: &Trajectory, gait: &GaitQuery) -> Found {
        let database = self.matching.database;
        let query = database.query(self.playing.frame, self.shown.as_ref(), trajectory);
        let best = database.search(&query, self.exclusion(), gait);
        Found {
            query,
            frame: best.as_ref().map(|best| best.frame),
            cost: best.map_or(f32::INFINITY, |best| best.cost),
        }
    }

    /// Returns the frame to show from now on.
    fn jump_to_better_frame(&self, motion: &mut MotionMatchingState) -> Option<usize> {
        // A turn right round may go either way, whichever way the prediction turns.
        const EITHER_WAY_TURN_RAD: f32 = 0.95 * std::f32::consts::PI;
        let database = self.matching.database;
        let gait = wanted_gait(
            self.matching.settings,
            &self.trajectory,
            &self.goal,
            &self.situation,
        );
        let mut best = self.along(&self.trajectory, &gait);
        if self.goal.turn_rad.abs() > EITHER_WAY_TURN_RAD {
            let mut other_way = self.trajectory;
            let future = &mut other_way.future;
            for point in future.positions_m.iter_mut().chain(&mut future.directions) {
                point.x = -point.x;
            }
            let other = self.along(&other_way, &gait);
            if other.cost < best.cost {
                best = other;
            }
        }
        let next_frame = (self.playing.next_frame())
            .filter(|frame| !gait.goes_too_far(&database.frames[*frame]));
        let playing_cost = next_frame.map_or(f32::INFINITY, |frame| {
            database.frame_cost(&best.query, frame, &gait)
        });
        let breakdown = |frame: Option<usize>| {
            frame.and_then(|frame| database.cost_breakdown(&best.query, frame, &gait))
        };
        motion.since_search_sec = 0.0;
        motion.last_searched_goal = Some(self.world_goal);
        motion.last_search = Some(LastSearch {
            trajectory: self.trajectory,
            query: best.query,
            goal: self.goal,
            situation: self.situation,
            exclusion: self.exclusion(),
        });
        motion.last_cost = if playing_cost.is_finite() {
            playing_cost
        } else {
            best.cost
        };
        motion.current_breakdown = breakdown(next_frame);
        motion.best_breakdown = breakdown(best.frame);
        let is_better = best.cost < playing_cost - self.cost_to_leave_playing(motion, &gait);
        let Some(frame) = best.frame.filter(|_| is_better) else {
            return self.playing.frame;
        };
        self.jump_to(frame, motion);
        self.commit_to_goal(motion, &gait);
        motion.last_cost = best.cost;
        Some(frame)
    }

    /// How much cheaper another clip must be to replace the playing one.
    fn cost_to_leave_playing(&self, motion: &MotionMatchingState, gait: &GaitQuery) -> f32 {
        let moving_goal = gait.goal.filter(|goal| goal.speed_mps > 0.0);
        let still_arrives = moving_goal.zip(motion.playing).is_some_and(|(goal, at)| {
            keeps_goal(motion.commitment.as_ref(), &self.world_goal)
                && self
                    .matching
                    .database
                    .find_arrival(at.clip, at.time_sec, &goal, &gait.arrival)
                    .is_some()
        });
        let leave_cost = if still_arrives {
            gait.arrival.leave_arriving_clip_cost
        } else {
            0.0
        };
        self.matching.settings.min_cost_improvement.max(leave_cost)
    }

    fn jump_to(&self, frame: usize, motion: &mut MotionMatchingState) {
        let frames = &self.matching.database.frames;
        let target = &frames[frame];
        // The search compared the poses of whole frames, but the clip plays between them, or on past its last one.
        let past_frame_sec = (self.playing.clip.zip(self.playing.frame))
            .map_or(0.0, |(at, compared)| {
                at.time_sec - frames[compared].time_sec
            });
        motion.jump_pending = true;
        motion.jump_from = self.playing.clip;
        motion.playing = Some(ClipMoment {
            clip: target.clip,
            time_sec: (target.time_sec + past_frame_sec).max(0.0),
        });
        motion.jump_count += u32::from(self.playing.clip.is_some());
    }

    fn commit_to_goal(&self, motion: &mut MotionMatchingState, gait: &GaitQuery) {
        motion.commitment = gait.goal.zip(motion.playing).map(|(goal, at)| {
            let arrive_after_sec = self
                .matching
                .database
                .find_arrival(at.clip, at.time_sec, &goal, &gait.arrival)
                .map_or(0.0, |arrival| arrival.after_sec);
            Commitment {
                arrive_at_clip_sec: at.time_sec + arrive_after_sec,
                goal: self.world_goal,
            }
        });
    }
}

pub fn jumps_between_motions(item: &WorkItem) -> bool {
    let motion = &item.run.motion_matching;
    motion.jump_pending
        && motion.jump_from.is_some()
        && motion.playing.is_some()
        && item.playback_delta_sec > 0.0
}

/// Both clips move through the jump, so the pose blends from the step of the left clip to that of the entered one.
pub fn begin_motion_jump_inertialization(item: &mut WorkItem, scratch: &mut WorkerScratch) {
    let motion = &item.run.motion_matching;
    let (Some(matching), Some(left), Some(entered)) =
        (Matching::of(item), motion.jump_from, motion.playing)
    else {
        return;
    };
    let mut clip_now = take(&mut scratch.pose_a);
    let mut clip_previous = take(&mut scratch.pose_b);
    let mut left_previous = take(&mut scratch.pose_c);
    let mut entered_previous = take(&mut scratch.pose_d);
    let step_sec = item.playback_delta_sec * motion.playback();
    let mut step_back = |at: ClipMoment, shown: &[JointTransform], previous: &mut Vec<_>| {
        let [from, to] =
            step_ending_at(at.time_sec, step_sec).map(|time_sec| ClipMoment { time_sec, ..at });
        matching.sample(item, to, &mut clip_now, scratch);
        matching.sample(item, from, &mut clip_previous, scratch);
        step_pose_back(&clip_now, &clip_previous, shown, previous);
    };
    step_back(left, &item.run.base_poses, &mut left_previous);
    step_back(entered, &item.mesh_run.local_poses, &mut entered_previous);
    let run = &mut *item.run;
    run.inertialization.begin(PoseChange {
        shown: &run.base_poses,
        previously_shown: &left_previous,
        destination: &item.mesh_run.local_poses,
        previous_destination: &entered_previous,
        delta_sec: item.playback_delta_sec,
        adds_last_fade: true,
    });
    scratch.pose_a = clip_now;
    scratch.pose_b = clip_previous;
    scratch.pose_c = left_previous;
    scratch.pose_d = entered_previous;
}

pub(crate) fn sample_motion_matching_pose(
    item: &mut WorkItem,
    matching: &Matching,
    scratch: &mut WorkerScratch,
) {
    let Some(at) = item.run.motion_matching.playing else {
        write_bind_pose(&item.bound.skeleton, &mut item.mesh_run.local_poses);
        return;
    };
    let mut pose = take(&mut item.mesh_run.local_poses);
    matching.sample(item, at, &mut pose, scratch);
    item.mesh_run.local_poses = pose;
    item.cache
        .last_active_clip_path
        .clone_from(&matching.settings.clips[at.clip].path);
}

/// What the playing clip does besides its pose: it turns and moves the entity and sets down feet.
pub(crate) fn advance_matched_clip(item: &mut WorkItem, matching: &Matching) {
    let Some(at) = item.run.motion_matching.playing else {
        return;
    };
    accumulate_motion_turn(item, matching, at);
    send_footsteps(item, matching);
    update_root_follow(item, matching, at);
    record_shown_root(item);
    record_debug_paths(item, matching, at);

    let database = matching.database;
    if let Some(frame) = item.run.motion_matching.current_frame {
        let shown = &mut item.run.pose_output;
        shown.clip_contacts = database.frames[frame].foot_stands;
        shown.clip_speed_mps = if item.root_offset.is_some() {
            0.0
        } else {
            database.hips_speed_mps(frame)
        };
        if !matching.settings.clip_moves_capsule {
            fit_step_rate(item);
        }
    }
}

/// Plays a clip that goes slower or faster than the entity at another rate. Stride warping does the rest.
fn fit_step_rate(item: &mut WorkItem) {
    const SHARE: f32 = 0.8;
    const MAX_LOG: f32 = 0.3;
    const HALF_LIFE_SEC: f32 = 0.05;
    const STANDING_SPEED_MPS: f32 = 0.3;
    let run = &mut *item.run;
    let (motion, clip_speed_mps) = (
        &mut run.motion_matching,
        &mut run.pose_output.clip_speed_mps,
    );
    *clip_speed_mps *= motion.gait_scale.speed();
    let speed_mps = item.input.local_move_velocity_xz_mps.length();
    let goal = if clip_speed_mps.min(speed_mps) > STANDING_SPEED_MPS {
        SHARE * (speed_mps / *clip_speed_mps).ln()
    } else {
        0.0
    };
    let left = share_left(item.playback_delta_sec, HALF_LIFE_SEC);
    motion.step_rate_log = goal
        .clamp(-MAX_LOG, MAX_LOG)
        .lerp(motion.step_rate_log, left);
    *clip_speed_mps *= motion.step_rate_log.exp();
}

/// A step lands when the other foot becomes the lower one.
fn send_footsteps(item: &mut WorkItem, matching: &Matching) {
    let motion = &mut item.run.motion_matching;
    let Some(frame) = motion.current_frame else {
        return;
    };
    let [left_m, right_m] = matching.database.foot_heights_m(frame);
    let margin_m = matching.settings.footstep_margin_m;
    let landed = match motion.lower_foot {
        None => {
            motion.lower_foot = Some(usize::from(left_m > right_m));
            return;
        }
        Some(0) if right_m < left_m - margin_m => 1,
        Some(1) if left_m < right_m - margin_m => 0,
        Some(_) => return,
    };
    motion.lower_foot = Some(landed);
    if item.playback_delta_sec <= 0.0 {
        return;
    }
    let foot = [Foot::Left, Foot::Right][landed];
    let speed_mps = item.input.local_move_velocity_xz_mps.length();
    for notify in &matching.graph.locomotion_notifies {
        if notify.foot == Some(foot) && speed_mps >= notify.min_speed_mps {
            item.notifies.push(AnimationNotifyMessage {
                event_name: notify.event_name,
                normalized_phase: notify.normalized_phase,
                locomotion_speed_mps: speed_mps,
                ..AnimationNotifyMessage::default()
            });
        }
    }
}

fn accumulate_motion_turn(item: &mut WorkItem, matching: &Matching, at: ClipMoment) {
    if item.playback_delta_sec <= 0.0 {
        return;
    }
    let clip_delta_sec = item.playback_delta_sec * item.run.motion_matching.playback();
    let step = matching.step_of(at, clip_delta_sec);
    let [from, to] = step;
    let turn_rad = wrap_signed_rad(to.yaw_rad - from.yaw_rad);
    *item
        .run
        .pending_root_motion
        .clip_turn_yaw_delta_rad
        .get_or_insert(0.0) += turn_rad;
    if matching.settings.clip_moves_capsule {
        move_capsule_with_clip(item, matching, at, step);
    }
}

/// The turn to add so that the clip faces the goal at the time it gets there.
fn steer_toward_goal(
    item: &WorkItem,
    matching: &Matching,
    at: ClipMoment,
    goal: &Goal,
    clip_yaw_rad: f32,
) -> f32 {
    let settings = matching.settings;
    let motion = &item.run.motion_matching;
    let playback = motion.playback();
    let arrive_at_clip_sec = motion
        .commitment
        .map_or(0.0, |chosen| chosen.arrive_at_clip_sec);
    let (ahead_sec, max_deg_per_sec) = if goal.travel_rad.is_some() && goal.speed_mps > 0.0 {
        (settings.aim_steer_sec, settings.aim_steer_deg_per_sec)
    } else {
        let arrives_in_sec = (arrive_at_clip_sec - at.time_sec) / playback;
        (
            settings.min_steer_sec.max(arrives_in_sec),
            settings.steer_deg_per_sec,
        )
    };
    let later = matching
        .database
        .root_at(at.clip, at.time_sec + ahead_sec * playback);
    let left_rad = wrap_signed_rad(goal.turn_rad - (later.yaw_rad - clip_yaw_rad));
    let max_rate = max_deg_per_sec.to_radians();
    (left_rad / ahead_sec).clamp(-max_rate, max_rate) * item.playback_delta_sec
}

fn move_capsule_with_clip(
    item: &mut WorkItem,
    matching: &Matching,
    at: ClipMoment,
    [from, to]: [MotionRoot; 2],
) {
    let delta_sec = item.playback_delta_sec;
    let settings = matching.settings;
    let goal = motion_goal(item.input);
    let mut travel_m = clip_travel(from, to, 0.0, item.run.motion_matching.gait_scale.travel);
    let mut turn_rad = wrap_signed_rad(to.yaw_rad - from.yaw_rad);
    let steer_rad = steer_toward_goal(item, matching, at, &goal, to.yaw_rad);
    let mut way_off_rad = 0.0;
    if goal.speed_mps > 0.0 {
        turn_rad += steer_rad;
        let max_change = settings.max_speed_change_ratio;
        let speed_ratio = travel_m.length() / (goal.speed_mps * delta_sec);
        if speed_ratio > 1.0 - 2.0 * max_change {
            travel_m *= (1.0 / speed_ratio).clamp(1.0 - max_change, 1.0 + max_change);
        }
        if let Some(travel_rad) = goal.travel_rad {
            let off_rad = wrap_signed_rad(travel_rad - yaw_rad_of_xz(travel_m));
            if off_rad.abs() < settings.arrival.max_goal_turn_error_deg.to_radians() {
                travel_m = yaw_forward_xz(travel_rad) * travel_m.length();
                way_off_rad = off_rad;
            }
        }
    } else {
        // The feet of a body that sways in place stay where they are.
        const SWAY_MPS: f32 = 0.015;
        if travel_m.length() < SWAY_MPS * delta_sec {
            travel_m = Vec2::ZERO;
        }
        if goal.travel_rad.is_some() {
            // A body that stands turns only while its clip steps round.
            let max_extra_rad = settings.standing_steer_ratio * turn_rad.abs();
            turn_rad += steer_rad.clamp(-max_extra_rad, max_extra_rad);
        }
    }

    // The capsule takes over the speed of a new clip as gradually as the body takes over its pose.
    let jumped = jumps_between_motions(item);
    let transition_half_life_sec = item
        .animated
        .as_ref()
        .map_or(0.0, |animated| animated.animator.transition_half_life_sec);
    let motion = &mut item.run.motion_matching;
    motion.way_off_rad = way_off_rad;
    let clip_mps = travel_m / delta_sec;
    if jumped {
        motion.leftover_mps = motion.travel_mps - clip_mps;
    }
    motion.leftover_mps *= share_left(delta_sec, transition_half_life_sec.max(1e-3));
    motion.travel_mps = clip_mps + motion.leftover_mps;
    // The entity's scale is applied to the move once more.
    let travel_m = motion.travel_mps * delta_sec / item.place.scale.y;
    let pending = &mut item.run.pending_root_motion;
    pending.add_move(Vec3::new(travel_m.x, 0.0, travel_m.y), turn_rad);
}

/// Lets the shown character walk as its clip does and pulls it softly to the capsule.
fn update_root_follow(item: &mut WorkItem, matching: &Matching, at: ClipMoment) {
    let settings = matching.settings;
    let delta_sec = item.playback_delta_sec;
    let motion = &mut item.run.motion_matching;
    if settings.root_follow_half_life_sec <= 0.0 {
        motion.root_follow = None;
        return;
    }
    let yaw_rad = item.place.yaw_rad();
    let position_m = ground_of(item.place.position_on_ground);
    let mut root = motion.root_follow.unwrap_or_default();
    if motion.root_follow.is_some() && delta_sec > 0.0 {
        let moved = position_m - motion.previous_entity_position_m;
        let moved_m = Vec2::new(moved.x as f32, moved.y as f32);
        let [from, to] = matching.step_of(at, delta_sec * motion.playback());
        let clip_turn_rad = wrap_signed_rad(to.yaw_rad - from.yaw_rad);
        let step_m = clip_travel(
            from,
            to,
            motion.previous_entity_yaw_rad + root.yaw_offset_rad,
            motion.gait_scale.travel,
        );
        root.offset_m += step_m - moved_m;
        root.yaw_offset_rad = wrap_signed_rad(
            root.yaw_offset_rad + clip_turn_rad
                - wrap_signed_rad(yaw_rad - motion.previous_entity_yaw_rad),
        );
        let step = ClipStep {
            step_m: step_m.length(),
            turn_rad: clip_turn_rad,
            capsule_moved_m: moved_m.length(),
        };
        pull_to_capsule(&mut root, settings, &step, delta_sec);
    }
    motion.root_follow = Some(root);
    motion.previous_entity_position_m = position_m;
    motion.previous_entity_yaw_rad = yaw_rad;
    item.root_offset = Some(to_model_offset(&item.place, root));
}

struct ClipStep {
    step_m: f32,
    turn_rad: f32,
    capsule_moved_m: f32,
}

fn pull_to_capsule(
    root: &mut RootFollow,
    settings: &MotionMatchingDescription,
    step: &ClipStep,
    delta_sec: f32,
) {
    const STANDING_TRAVEL_M: f32 = 1e-5;
    let pulled = |half_life_sec: f32| 1.0 - share_left(delta_sec, half_life_sec);
    let mut pull_m = root.offset_m * pulled(settings.root_follow_half_life_sec);
    let mut yaw_pull_rad =
        root.yaw_offset_rad * pulled(settings.root_yaw_follow_half_life_sec.max(1e-3));
    if settings.root_pull_ratio > 0.0 {
        let idle_pull_m = if step.capsule_moved_m > STANDING_TRAVEL_M {
            settings.idle_pull_speed_mps * delta_sec
        } else {
            0.0
        };
        let max_pull_m = settings.root_pull_ratio * step.step_m + idle_pull_m;
        let pull_length_m = pull_m.length();
        if pull_length_m > max_pull_m && pull_length_m > 1e-7 {
            pull_m *= max_pull_m / pull_length_m;
        }
        let max_yaw_pull_rad = settings.root_pull_ratio * step.turn_rad.abs()
            + settings.idle_yaw_pull_deg_per_sec.to_radians() * delta_sec;
        yaw_pull_rad = yaw_pull_rad.clamp(-max_yaw_pull_rad, max_yaw_pull_rad);
    }
    root.offset_m -= pull_m;
    root.yaw_offset_rad -= yaw_pull_rad;
    let length_m = root.offset_m.length();
    if length_m > settings.max_root_offset_m && length_m > 1e-6 {
        root.offset_m *= settings.max_root_offset_m / length_m;
    }
    let max_yaw_rad = settings.max_root_yaw_offset_deg.to_radians();
    root.yaw_offset_rad = root.yaw_offset_rad.clamp(-max_yaw_rad, max_yaw_rad);
}

fn to_model_offset(place: &EntityPlace, root: RootFollow) -> RootFollow {
    RootFollow {
        offset_m: rotated_on_ground(place.rotation.inverse(), root.offset_m) / place.scale.y,
        ..root
    }
}

/// Brings the shown character back to its capsule while no clip of the database plays.
pub(crate) fn fade_root_offset(item: &mut WorkItem) {
    const ON_CAPSULE: f32 = 1e-3;
    let Some((settings, mut root)) = item
        .motion_settings()
        .zip(item.run.motion_matching.root_follow)
    else {
        return;
    };
    let left = |half_life_sec: f32| share_left(item.playback_delta_sec, half_life_sec.max(1e-3));
    root.offset_m *= left(settings.root_follow_half_life_sec);
    root.yaw_offset_rad *= left(settings.root_yaw_follow_half_life_sec);
    let is_on_capsule =
        root.offset_m.length() < ON_CAPSULE && root.yaw_offset_rad.abs() < ON_CAPSULE;
    let motion = &mut item.run.motion_matching;
    motion.previous_entity_position_m = ground_of(item.place.position_on_ground);
    motion.previous_entity_yaw_rad = item.place.yaw_rad();
    motion.root_follow = (!is_on_capsule).then_some(root);
    if !is_on_capsule {
        item.root_offset = Some(to_model_offset(&item.place, root));
    }
}

fn record_shown_root(item: &mut WorkItem) {
    let motion = &mut item.run.motion_matching;
    let root = motion.root_follow.unwrap_or_default();
    motion.history.record(
        ground_of(item.place.position_on_ground) + to_f64(root.offset_m),
        item.place.yaw_rad() + root.yaw_offset_rad,
        item.playback_delta_sec * motion.playback(),
    );
}

fn record_debug_paths(item: &mut WorkItem, matching: &Matching, at: ClipMoment) {
    let capsule_m = ground_of(item.place.position);
    let predicted_m = item.run.trajectory.path.future.positions_m;
    let motion = &mut item.run.motion_matching;
    let travel = motion.gait_scale.travel;
    motion.predicted_path_world_m = predicted_m.map(|position_m| {
        capsule_m + to_f64(rotated_on_ground(item.place.rotation, position_m * travel))
    });

    let root = motion.root_follow.unwrap_or_default();
    let shown_m = capsule_m + to_f64(root.offset_m);
    let shown_yaw_rad = item.place.yaw_rad() + root.yaw_offset_rad;
    let root_at = |time_sec: f32| matching.database.root_at(at.clip, time_sec);
    let from = root_at(at.time_sec);
    motion.playing_path_world_m = TRAJECTORY_TIMES_SEC.map(|ahead_sec| {
        let to = root_at(at.time_sec + ahead_sec);
        shown_m + to_f64(clip_travel(from, to, shown_yaw_rad, travel))
    });
}

/// Hands a steady walk to the blend space of the graph, and takes it back at a turn, a start or a stop. `true` when the
/// blend space takes over.
pub(crate) fn steady_gait_starts(item: &mut WorkItem) -> bool {
    let has_blend_space = item
        .graph()
        .is_some_and(|played| !played.samples().is_empty());
    let matching = Matching::of(item)
        .filter(|matching| matching.settings.steady_gait_blend && has_blend_space);
    let run = &mut *item.run;
    let motion = &mut run.motion_matching;
    let Some(Matching { settings, .. }) = matching else {
        motion.plays_blend_space = false;
        motion.steady_gait_sec = 0.0;
        return false;
    };
    if item.playback_delta_sec <= 0.0 || !run.trajectory.predicted || run.pending_inertialization {
        return false;
    }
    let max_turn_rad = settings.steady_gait_max_turn_deg.to_radians();
    let is_on_capsule = motion.root_follow.is_none_or(|root| {
        root.offset_m.length() <= settings.steady_gait_max_root_offset_m
            && root.yaw_offset_rad.abs() <= max_turn_rad * 0.5
    });
    let is_steady = is_on_capsule
        && run
            .trajectory
            .path
            .is_steady_gait(max_turn_rad, &settings.activities);
    motion.steady_gait_sec = if is_steady {
        motion.steady_gait_sec + item.playback_delta_sec
    } else {
        0.0
    };
    let wants_blend = if motion.plays_blend_space {
        is_steady
    } else {
        motion.steady_gait_sec >= settings.steady_gait_hold_sec
    };
    if wants_blend == motion.plays_blend_space {
        return false;
    }
    motion.source_switch_count += 1;
    motion.plays_blend_space = wants_blend;
    motion.steady_gait_sec = 0.0;
    motion.playing = None;
    motion.history = RootHistory::default();
    start_transition(item);
    wants_blend
}
