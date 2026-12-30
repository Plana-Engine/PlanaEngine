use std::array;

use plana_core::math::{Mat4, Vec2, Vec3, wrap_signed_rad, yaw_rad_of_xz};
use plana_core::reflect::Reflect;

use super::database::{Activity, DatabaseFrame, MotionDatabase, Track, normalized};
use super::root::MotionRoot;
use super::trajectory::Trajectory;
use super::{FEATURE_COUNT, Features, MotionClip, Situation, feature};

/// The pose on screen, for a search without a clip that plays.
#[derive(Clone, Copy, Debug)]
pub struct ShownPose {
    pub hips_model: Mat4,
    /// None: the hips tell where the body faces.
    pub facing_yaw_rad: Option<f32>,
    /// Left, right.
    pub feet_m: [Vec3; 2],
    pub previous_hips_m: Vec3,
    pub previous_feet_m: [Vec3; 2],
    pub delta_sec: f32,
}

/// Where the player asks to go, seen from the character. No speed asks to stand.
#[derive(Clone, Copy, Debug, Default)]
pub struct Goal {
    pub turn_rad: f32,
    /// The character goes this way while it faces `turn_rad`. None: it faces its way.
    pub travel_rad: Option<f32>,
    pub speed_mps: f32,
}

#[derive(Clone, Copy, Debug, Reflect)]
pub struct ArrivalRules {
    /// Cost of a frame whose clip never gets to the goal; 0 turns arrival off.
    #[field(at_least = 0.0)]
    pub miss_goal_cost: f32,
    /// Cost of each degree that the capsule must turn by itself because the clip turns too little or too much.
    #[field(at_least = 0.0)]
    pub steer_cost_per_deg: f32,
    /// How much better another clip must be to replace one that still gets to the goal.
    #[field(default = 50.0, at_least = 0.0)]
    pub leave_arriving_clip_cost: f32,
    #[field(default = 40.0, at_least = 0.0)]
    pub max_goal_turn_error_deg: f32,
    #[field(default = 0.55, at_least = 0.0)]
    pub min_goal_speed_ratio: f32,
    #[field(default = 1.25, at_least = 0.0)]
    pub max_goal_speed_ratio: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct Arrival {
    pub after_sec: f32,
    pub turn_left_rad: f32,
    /// How far the clip's way is off the asked one, once the character faces as asked.
    pub travel_left_rad: f32,
}

/// What a frame should be like besides its pose and its way.
#[derive(Clone, Copy, Debug, Default)]
pub struct GaitQuery<'a> {
    pub running: Option<bool>,
    pub mismatch_cost: f32,
    pub run_speed_mps: f32,
    pub flight_also_runs: bool,
    pub min_remaining_sec: f32,
    /// Only frames from where the clip goes no farther than this.
    pub max_way_left_m: Option<f32>,
    pub activity: Option<Activity>,
    pub activity_mismatch_cost: f32,
    pub goal: Option<Goal>,
    pub arrival: ArrivalRules,
    /// Those of the database, or none to search all of it alike.
    pub clips: &'a [MotionClip],
    pub situation: Situation,
    pub aims: bool,
}

impl GaitQuery<'_> {
    pub fn goes_too_far(&self, frame: &DatabaseFrame) -> bool {
        (self.max_way_left_m).is_some_and(|way_m| frame.way_left_m > way_m)
    }

    pub fn plays(&self, clip: usize) -> bool {
        (self.clips.get(clip)).is_none_or(|clip| clip.plays_in(self.situation, self.aims))
    }
}

/// The part of a clip that a search leaves out.
#[derive(Clone, Copy, Debug)]
pub struct SearchExclusion {
    pub clip: usize,
    pub time_sec: f32,
    pub window_sec: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct SearchResult {
    pub frame: usize,
    pub cost: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct CostBreakdown {
    pub foot_position: f32,
    pub foot_velocity: f32,
    pub hips_velocity: f32,
    pub trajectory_position: f32,
    pub trajectory_direction: f32,
    pub past_trajectory_position: f32,
    pub past_trajectory_direction: f32,
    pub gait_mismatch: f32,
    pub clip_choice: f32,
}

impl CostBreakdown {
    pub fn total(&self) -> f32 {
        self.foot_position
            + self.foot_velocity
            + self.hips_velocity
            + self.trajectory_position
            + self.trajectory_direction
            + self.past_trajectory_position
            + self.past_trajectory_direction
            + self.gait_mismatch
            + self.clip_choice
    }
}

impl MotionDatabase {
    /// What to search for: the pose of the frame that plays, or else the shown one, and the way to go.
    pub fn query(
        &self,
        current_frame: Option<usize>,
        shown: Option<&ShownPose>,
        trajectory: &Trajectory,
    ) -> Features {
        let mut query = [0.0; FEATURE_COUNT];
        if let Some(row) = current_frame.and_then(|frame| self.features.get(frame)) {
            query = *row;
        } else if let Some(shown) = shown.filter(|shown| shown.delta_sec > 0.0) {
            let pose = self.pose_features(shown);
            query[..feature::TRAJECTORY_POSITION]
                .copy_from_slice(&pose[..feature::TRAJECTORY_POSITION]);
        }
        let mut write = |at: usize, points: &[Vec2; 3]| {
            for (point, value) in points.iter().enumerate() {
                for (axis, value) in [value.x, value.y].into_iter().enumerate() {
                    let column = at + point * 2 + axis;
                    query[column] = (value - self.offset[column]) / self.scale[column];
                }
            }
        };
        write(feature::TRAJECTORY_POSITION, &trajectory.future.positions_m);
        write(feature::TRAJECTORY_DIRECTION, &trajectory.future.directions);
        if let Some(past) = &trajectory.past {
            write(feature::PAST_POSITION, &past.positions_m);
            write(feature::PAST_DIRECTION, &past.directions);
        }
        query
    }

    fn pose_features(&self, shown: &ShownPose) -> Features {
        let mut root = MotionRoot::of_hips(&shown.hips_model, self.hips_bind_rotation);
        root.yaw_rad = shown.facing_yaw_rad.unwrap_or(root.yaw_rad);
        let track = Track {
            hips: vec![shown.previous_hips_m, shown.hips_model.w_axis.truncate()],
            feet: array::from_fn(|foot| vec![shown.previous_feet_m[foot], shown.feet_m[foot]]),
            roots: vec![root, root],
        };
        let features = track.features(1, 1.0 / shown.delta_sec);
        normalized(&features, &self.offset, &self.scale)
    }

    /// When the clip moves as the goal asks; nothing when it never does.
    pub fn find_arrival(
        &self,
        clip: usize,
        time_sec: f32,
        goal: &Goal,
        rules: &ArrivalRules,
    ) -> Option<Arrival> {
        const FIRST_SEC: f32 = 0.5;
        const STEP_SEC: f32 = 0.1;
        const STEPS: u8 = 20;
        const MEASURED_SEC: f32 = 0.3;
        const STANDING_MPS: f32 = 0.15;
        const STEADY_TURN_RAD: f32 = 0.25;
        let end_sec = self.duration_sec(clip);
        let start_yaw_rad = self.root_at(clip, time_sec).yaw_rad;
        let max_turn_error_rad = rules.max_goal_turn_error_deg.to_radians();
        let turn_left_at =
            |root: &MotionRoot| wrap_signed_rad(goal.turn_rad - (root.yaw_rad - start_yaw_rad));
        let stands = goal.speed_mps <= 0.0;
        for step in 0..STEPS {
            let after_sec = FIRST_SEC + f32::from(step) * STEP_SEC;
            let from_sec = time_sec + after_sec;
            let to_sec = from_sec + MEASURED_SEC;
            if to_sec > end_sec {
                return None;
            }
            let from = self.root_at(clip, from_sec);
            if turn_left_at(&from).abs() >= max_turn_error_rad {
                continue;
            }
            let to = self.root_at(clip, to_sec);
            let travel_m = to.position_m - from.position_m;
            let speed_mps = travel_m.x.hypot(travel_m.z) / MEASURED_SEC;
            let moves_as_asked = if stands {
                speed_mps < STANDING_MPS
            } else {
                speed_mps > rules.min_goal_speed_ratio * goal.speed_mps
                    && speed_mps < rules.max_goal_speed_ratio * goal.speed_mps
                    && wrap_signed_rad(to.yaw_rad - from.yaw_rad).abs() < STEADY_TURN_RAD
            };
            let travel_left_rad = match goal.travel_rad {
                Some(travel_rad) if !stands => {
                    let way = yaw_rad_of_xz(Vec2::new(travel_m.x, travel_m.z)) - to.yaw_rad;
                    wrap_signed_rad(travel_rad - goal.turn_rad - way)
                }
                _ => 0.0,
            };
            if moves_as_asked && travel_left_rad.abs() < max_turn_error_rad {
                return Some(Arrival {
                    after_sec,
                    turn_left_rad: if stands && goal.travel_rad.is_none() {
                        0.0
                    } else {
                        turn_left_at(&to)
                    },
                    travel_left_rad,
                });
            }
        }
        None
    }

    fn clip_choice_cost(&self, frame: &DatabaseFrame, gait: &GaitQuery) -> f32 {
        let own_cost = gait.clips.get(frame.clip).map_or(0.0, |clip| clip.cost);
        let Some(goal) = &gait.goal else {
            return own_cost;
        };
        let arrival = self.find_arrival(frame.clip, frame.time_sec, goal, &gait.arrival);
        own_cost
            + arrival.map_or(gait.arrival.miss_goal_cost, |arrival| {
                let left_rad = arrival.turn_left_rad.abs() + arrival.travel_left_rad.abs();
                gait.arrival.steer_cost_per_deg * left_rad.to_degrees()
            })
    }

    /// Infinite for a frame that is not there.
    pub fn frame_cost(&self, query: &Features, frame: usize, gait: &GaitQuery) -> f32 {
        self.frames.get(frame).map_or(f32::INFINITY, |described| {
            let start = gait_cost(described, gait);
            distance_from(start, query, &self.features[frame], f32::INFINITY)
                + self.clip_choice_cost(described, gait)
        })
    }

    pub fn cost_breakdown(
        &self,
        query: &Features,
        frame: usize,
        gait: &GaitQuery,
    ) -> Option<CostBreakdown> {
        let described = self.frames.get(frame)?;
        let row = &self.features[frame];
        let between = |begin: usize, end: usize| {
            distance_from(0.0, &query[begin..end], &row[begin..end], f32::INFINITY)
        };
        Some(CostBreakdown {
            foot_position: between(feature::FOOT_POSITION, feature::FOOT_VELOCITY),
            foot_velocity: between(feature::FOOT_VELOCITY, feature::HIPS_VELOCITY),
            hips_velocity: between(feature::HIPS_VELOCITY, feature::TRAJECTORY_POSITION),
            trajectory_position: between(
                feature::TRAJECTORY_POSITION,
                feature::TRAJECTORY_DIRECTION,
            ),
            trajectory_direction: between(feature::TRAJECTORY_DIRECTION, feature::PAST_POSITION),
            past_trajectory_position: between(feature::PAST_POSITION, feature::PAST_DIRECTION),
            past_trajectory_direction: between(feature::PAST_DIRECTION, FEATURE_COUNT),
            gait_mismatch: gait_cost(described, gait),
            clip_choice: self.clip_choice_cost(described, gait),
        })
    }

    /// The frame that costs least; the first of those that cost the same.
    pub fn search(
        &self,
        query: &Features,
        exclusion: Option<SearchExclusion>,
        gait: &GaitQuery,
    ) -> Option<SearchResult> {
        const TIE_COST_RATIO: f32 = 1.0e-4;
        let mut best = None;
        let mut wins_below = f32::INFINITY;
        for (index, (frame, row)) in self.frames.iter().zip(&self.features).enumerate() {
            if !gait.plays(frame.clip) || is_left_out(frame, exclusion, gait) {
                continue;
            }
            let mut cost = distance_from(gait_cost(frame, gait), query, row, wins_below);
            if cost < wins_below {
                cost += self.clip_choice_cost(frame, gait);
            }
            if cost < wins_below {
                best = Some(SearchResult { frame: index, cost });
                wins_below = cost * (1.0 - TIE_COST_RATIO);
            }
        }
        best
    }

    /// The best frame of each clip, also of those that the situation leaves out, the cheapest first.
    pub fn best_of_each_clip(
        &self,
        query: &Features,
        exclusion: Option<SearchExclusion>,
        gait: &GaitQuery,
    ) -> Vec<SearchResult> {
        let mut best: Vec<Option<SearchResult>> = vec![None; self.roots.len()];
        for (index, frame) in self.frames.iter().enumerate() {
            if is_left_out(frame, exclusion, gait) {
                continue;
            }
            let cost = self.frame_cost(query, index, gait);
            let best = &mut best[frame.clip];
            if best.is_none_or(|best| cost < best.cost) {
                *best = Some(SearchResult { frame: index, cost });
            }
        }
        let mut best: Vec<_> = best.into_iter().flatten().collect();
        best.sort_by(|a, b| a.cost.total_cmp(&b.cost));
        best
    }
}

fn is_left_out(
    frame: &DatabaseFrame,
    exclusion: Option<SearchExclusion>,
    gait: &GaitQuery,
) -> bool {
    exclusion.is_some_and(|left_out| {
        left_out.clip == frame.clip
            && (frame.time_sec - left_out.time_sec).abs() <= left_out.window_sec
    }) || (gait.min_remaining_sec > 0.0 && frame.remaining_sec < gait.min_remaining_sec)
        || gait.goes_too_far(frame)
}

/// `start` and the squared distance, or something above `stop_at` once it gets there.
fn distance_from(start: f32, query: &[f32], row: &[f32], stop_at: f32) -> f32 {
    let mut cost = start;
    for (wanted, found) in query.iter().zip(row) {
        if cost >= stop_at {
            break;
        }
        let delta = wanted - found;
        cost += delta * delta;
    }
    cost
}

fn gait_cost(frame: &DatabaseFrame, gait: &GaitQuery) -> f32 {
    let mut cost = 0.0;
    if let Some(wants_to_run) = gait.running {
        let runs = if gait.run_speed_mps > 0.0 {
            frame.end_speed_mps > gait.run_speed_mps || (gait.flight_also_runs && frame.running)
        } else {
            frame.running
        };
        if runs != wants_to_run {
            cost += gait.mismatch_cost;
        }
    }
    if gait
        .activity
        .is_some_and(|activity| activity != frame.activity)
    {
        cost += gait.activity_mismatch_cost;
    }
    cost
}
