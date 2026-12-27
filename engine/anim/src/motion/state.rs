use plana_core::math::{DVec2, Vec2};

use super::{CostBreakdown, RootHistory, Trajectory};

/// The way that the entity's own motion leads to.
#[derive(Clone, Copy, Debug, Default)]
pub struct TrajectoryState {
    pub predicted: bool,
    pub path: Trajectory,
    pub previous: Option<PreviousMotion>,
    pub yaw_rate_rad_per_sec: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct PreviousMotion {
    pub velocity_mps: Vec2,
    pub yaw_rad: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct WorldGoal {
    pub yaw_rad: f32,
    pub travel_yaw_rad: Option<f32>,
    pub speed_mps: f32,
}

/// The goal that the playing clip was chosen for.
#[derive(Clone, Copy, Debug)]
pub struct Commitment {
    pub arrive_at_clip_sec: f32,
    pub goal: WorldGoal,
}

#[derive(Clone, Copy, Debug)]
pub struct ClipMoment {
    pub clip: usize,
    pub time_sec: f32,
}

/// How far the shown character is from its capsule, which it follows softly.
#[derive(Clone, Copy, Debug, Default)]
pub struct RootFollow {
    pub offset_m: Vec2,
    pub yaw_offset_rad: f32,
}

/// What motion matching carries to the next tick.
#[derive(Clone, Debug, Default)]
pub struct MotionMatchingState {
    /// None while no clip of the database is shown.
    pub playing: Option<ClipMoment>,
    pub since_search_sec: f32,
    pub current_frame: Option<usize>,
    pub jump_pending: bool,
    pub jump_from: Option<ClipMoment>,
    pub last_query: Trajectory,
    pub commitment: Option<Commitment>,
    pub last_searched_goal: Option<WorldGoal>,
    /// 0 is the left one.
    pub lower_foot: Option<usize>,
    pub root_follow: Option<RootFollow>,
    pub travel_mps: Vec2,
    pub leftover_mps: Vec2,
    pub previous_entity_position_m: DVec2,
    pub previous_entity_yaw_rad: f32,
    pub predicted_path_world_m: [DVec2; 3],
    pub playing_path_world_m: [DVec2; 3],
    pub history: RootHistory,
    pub last_cost: f32,
    pub jump_count: u32,
    pub plays_blend_space: bool,
    pub steady_gait_sec: f32,
    pub source_switch_count: u32,
    /// Nothing while there is no such frame.
    pub current_breakdown: Option<CostBreakdown>,
    pub best_breakdown: Option<CostBreakdown>,
}
